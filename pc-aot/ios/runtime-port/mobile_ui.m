/* SPDX-License-Identifier: GPL-3.0-only
 * Native controls are outside the D3D9 render pass. No game-memory hooks,
 * guest addresses, process snapshots or original installation edits. */
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#import <dispatch/dispatch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <math.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "mobile_ui.h"
#include "mobile_core.h"
#include "mod_loading_menu_host.h"
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
#include "mod_ece_shortcut.h"
#include "mod_ece_request.h"
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_IOS_TOUCH_MENU_FIXTURE)
#define SKYRIM_ECE_CAMERA_UI 1
#include "mod_ece_camera.h"
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
#include "mod_ece_body.h"
#include "ece_quest_face.h"
#endif
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
#include "mod_menu_focus_host.h"
#endif
#include "benchmark.h"
#include "autosave_preferences.h"
#include "ios_runtime.h"
#include "performance_metrics.h"
#include "lock_metrics.h"
#include "pipeline_cache_control.h"
#include "device_policy.h"
#include "present_pacing_core.h"
#include "lightweight_core.h"
#include "game_language.h"
#import "ui_language_layout.h"
#import "settings_home.h"
#include "mod_plugins.h"
#include "mod_manager.h"
#include "diagnostic_upload.h"
#include "diagnostic_schema.h"
#include "water_probe.h"
#include "lifecycle_runtime.h"

static NSMutableDictionary *settings;
static NSDictionary *startup;
static int startupMeshLevel, startupMeshMerge;
static NSString *profilePath;
static __weak UIWindow *hostWindow;
static uint64_t frameCount;
static UIBackgroundTaskIdentifier cacheBackgroundTask;
static uint64_t cacheCheckpointTicket;
static BOOL cacheCheckpointQueued;
static dispatch_queue_t cacheCheckpointQueue;
static BOOL shaderSettingsVisible, cacheForegroundQueued;
static SkyrimGameLanguagePacks gameLanguagePacks;
static SkyrimGameLanguage gameLanguage;
static BOOL gameLanguagePrepared;

// kind: 0 background, 1 settings; phase: 0 entered, 1 save returned.
// Log on the worker before save, not only in the eventual main-queue callback:
// an app exit/suspension can otherwise hide which boundary was reached.
static void logCacheWorker(uint64_t ticket, unsigned kind, unsigned phase,
                           uint64_t queued, uint64_t entered) {
    const int savedErrno = errno;
    const uint64_t now = skyrim_perf_now_ns();
    fprintf(stderr, "IOS_PIPE_CACHE event=worker ticket=%llu kind=%u phase=%u queue_wait_ns=%llu elapsed_ns=%llu monotonic_ns=%llu\n",
        (unsigned long long)ticket, kind, phase,
        (unsigned long long)(queued && entered >= queued ? entered - queued : 0),
        (unsigned long long)(entered && now >= entered ? now - entered : 0),
        (unsigned long long)now);
    errno = savedErrno;
}

static void shaderSettingsPermission(BOOL visible) {
    shaderSettingsVisible = visible;
    skyrim_pipeline_checkpoint_foreground_permission(visible &&
        skyrim_mobile_shader_option(SKYRIM_SHADER_SAVE_IN_SETTINGS) &&
        UIApplication.sharedApplication.applicationState == UIApplicationStateActive);
}

static void checkpointWhileSettingsVisible(void) {
    if (!shaderSettingsVisible || cacheForegroundQueued ||
        !skyrim_mobile_shader_option(SKYRIM_SHADER_SAVE_IN_SETTINGS) ||
        UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;
    cacheForegroundQueued = YES;
    const uint64_t queued = skyrim_perf_now_ns();
    dispatch_async(cacheCheckpointQueue, ^{
        const uint64_t entered = skyrim_perf_now_ns();
        // Eligibility and registry admission run on this worker, never UIKit.
        uint64_t ticket = skyrim_pipeline_checkpoint_foreground_begin();
        if (ticket) {
            logCacheWorker(ticket, 1, 0, queued, entered);
            skyrim_pipeline_checkpoint_save(ticket);
            logCacheWorker(ticket, 1, 1, queued, entered);
        }
        dispatch_async(dispatch_get_main_queue(), ^{ cacheForegroundQueued = NO; });
    });
}

// Finish source: 0 completed, 1 resumed, 2 background allowance expired.
static void finishCacheCheckpoint(uint64_t ticket, unsigned source) {
    const BOOL cancel = source != 0;
    fprintf(stderr, "IOS_PIPE_CACHE event=finish ticket=%llu source=%u current=%u task_valid=%u\n",
        (unsigned long long)ticket, source, (unsigned)(ticket == cacheCheckpointTicket),
        (unsigned)(cacheBackgroundTask != UIBackgroundTaskInvalid));
    if (cancel) skyrim_pipeline_checkpoint_cancel(ticket);
    if (ticket != cacheCheckpointTicket) return;
    UIBackgroundTaskIdentifier task = cacheBackgroundTask;
    cacheBackgroundTask = UIBackgroundTaskInvalid;
    cacheCheckpointQueued = NO;
    if (task != UIBackgroundTaskInvalid) [UIApplication.sharedApplication endBackgroundTask:task];
}

static void preparePipelineCacheCheckpoint(void) {
    if (cacheBackgroundTask != UIBackgroundTaskInvalid) {
        fprintf(stderr, "IOS_PIPE_CACHE event=prepare ticket=%llu task_valid=1 reused=1\n", (unsigned long long)cacheCheckpointTicket);
        return;
    }
    const uint64_t ticket = skyrim_pipeline_checkpoint_begin();
    cacheCheckpointTicket = ticket;
    cacheBackgroundTask = [UIApplication.sharedApplication beginBackgroundTaskWithName:@"Pipeline cache" expirationHandler:^{
        finishCacheCheckpoint(ticket, 2);
    }];
    fprintf(stderr, "IOS_PIPE_CACHE event=prepare ticket=%llu task_valid=%u reused=0\n",
        (unsigned long long)ticket, (unsigned)(cacheBackgroundTask != UIBackgroundTaskInvalid));
    if (cacheBackgroundTask == UIBackgroundTaskInvalid) {
        skyrim_pipeline_checkpoint_cancel(ticket); return;
    }
}

static void checkpointPipelineCache(void) {
    unsigned reason = cacheBackgroundTask == UIBackgroundTaskInvalid ? 1 : cacheCheckpointQueued ? 2 : 0;
    fprintf(stderr, "IOS_PIPE_CACHE event=queue ticket=%llu reason=%u\n", (unsigned long long)cacheCheckpointTicket, reason);
    if (reason) return;
    cacheCheckpointQueued = YES;
    const uint64_t ticket = cacheCheckpointTicket;
    const uint64_t queued = skyrim_perf_now_ns();
    dispatch_async(cacheCheckpointQueue, ^{
        const uint64_t entered = skyrim_perf_now_ns();
        logCacheWorker(ticket, 0, 0, queued, entered);
        skyrim_pipeline_checkpoint_save(ticket);
        logCacheWorker(ticket, 0, 1, queued, entered);
        dispatch_async(dispatch_get_main_queue(), ^{ finishCacheCheckpoint(ticket, 0); });
    });
}
static int renderWidth, renderHeight;
static BOOL renderTrial720;
static BOOL renderRecovery, renderAttempt;
static const int trialHeight = 720;
static unsigned iniCount;
static NSTimeInterval mobileTime(void) { return (double)skyrim_mobile_now()/1e9; }
static struct { const char *section, *key; char value[48]; } ini[40];
/* Explain uneven refresh cadence for the display-pacing trial and 45 FPS. */
static NSString *unevenCadenceNote(void);
static double value(NSString *key, double fallback) {
    id number = settings[key];
    return [number isKindOfClass:NSNumber.class] && isfinite([number doubleValue]) ? [number doubleValue] : fallback;
}
static void logDiagnosticSettings(void) {
    /* Restart-only values describe this running session, not pending changes.
     * The language result record separately reports the actual pack fallback. */
    const char *keys[] = {"fps", "thermal", "language", "verbose", "hud", "resolution",
        "texture", "anisotropy", "fxaa", "msaa", "shadow", "shadowDistance", "grass",
        "objects", "water", "decals", "autosave", "game_text", "game_voices", "lightweight", "grids", "meshopt", "meshoptMerge"};
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        NSString *key = [NSString stringWithUTF8String:keys[i]];
        BOOL live = i <= SKYRIM_DIAG_SETTING_LANGUAGE || i == SKYRIM_DIAG_SETTING_HUD;
        double fallback = (i >= SKYRIM_DIAG_SETTING_TEXTURE && i <= SKYRIM_DIAG_SETTING_AUTOSAVE) ? -1 :
            i == SKYRIM_DIAG_SETTING_HUD ? 1 : 0;
        NSNumber *n = (live ? settings : startup)[key];
        if (i == SKYRIM_DIAG_SETTING_MESHOPT) n = @(startupMeshLevel);
        else if (i == SKYRIM_DIAG_SETTING_MESHOPT_MERGE) n = @(startupMeshMerge);
        if (![n isKindOfClass:NSNumber.class]) n = nil;
        double v = n ? n.doubleValue : fallback;
        if (isfinite(v) && fabs(v) <= 1e9)
            fprintf(stderr, "IOS_DIAG_SETTING key=%u value=%.6f\n", i, v);
    }
}
/* New installs start in a supported device language. Existing installations
 * retain their explicit choice or the original English fallback. */
static NSString *L(NSString *english, NSString *japanese) {
    return SKUIString(SKUILanguageFromPreference(settings[@"language"]), english, japanese);
}
static double clamp(double x, double lo, double hi) { return fmin(hi, fmax(lo, x)); }
static void persist(void) {
    [NSUserDefaults.standardUserDefaults setObject:settings forKey:@"mobile-settings-v1"];
    skyrim_mobile_set_limit((unsigned)value(@"fps", 0), value(@"thermal", 0) != 0);
}
static void addINI(const char *section, const char *key, double v) {
    if (iniCount >= sizeof ini / sizeof ini[0]) abort();
    ini[iniCount].section = section; ini[iniCount].key = key;
    snprintf(ini[iniCount].value, sizeof ini[iniCount].value, "%.4f", v);
    ++iniCount;
}
static void integerINI(const char *section, const char *key, double v) {
    addINI(section, key, v);
    snprintf(ini[iniCount - 1].value, sizeof ini[0].value, "%d", (int)v);
}

static NSArray<NSNumber *> *fpsChoices(void) { return @[@0,@24,@30,@40,@45,@60]; }

static BOOL customRenderSize(NSDictionary *preferences, int *width, int *height) {
    if ([preferences[@"resolution"] intValue]) return NO;
    double w = [preferences[@"customRenderWidth"] doubleValue];
    double h = [preferences[@"customRenderHeight"] doubleValue];
    if (!(w >= 320 && w <= 8192 && h >= 240 && h <= w) || w != trunc(w) || h != trunc(h))
        return NO;
    *width = (int)w;
    *height = (int)h;
    return skyrim_mobile_valid_custom_size(*width, *height);
}

static void clearCustomRenderSize(void) {
    [settings removeObjectForKey:@"customRenderWidth"];
    [settings removeObjectForKey:@"customRenderHeight"];
}

/* The explicit selection whitelist is shared with the settings screen. */
static NSArray<NSDictionary *> *graphicsRows(void) {
    return @[
      @{@"key":@"resolution", @"title":L(@"Render resolution", @"描画解像度"),
        @"values":@[@0,@360,@540,@576,@600,@640,@720,@900,@1080,@2160],
        @"labels":@[L(@"Keep current", @"維持"),@"360p",@"540p",@"576p",@"600p",@"640p",@"720p",@"900p",@"1080p",L(@"Native pixels", @"画面の実ピクセル数")]},
      @{@"key":@"texture", @"title":L(@"Textures", @"テクスチャ"), @"values":@[@-1,@2,@1,@0], @"labels":@[L(@"Keep current", @"維持"),L(@"Low", @"低"),L(@"Medium", @"中"),L(@"Original resolution", @"元の解像度")]},
      @{@"key":@"anisotropy", @"title":L(@"Anisotropic filtering", @"異方性フィルター"), @"values":@[@-1,@1,@2,@4,@8,@16]},
      @{@"key":@"fxaa", @"title":@"FXAA", @"values":@[@-1,@0,@1], @"labels":@[L(@"Keep current", @"維持"),L(@"Off", @"オフ"),L(@"On", @"オン")]},
      @{@"key":@"msaa", @"title":@"MSAA", @"values":@[@-1,@0,@2,@4,@8], @"labels":@[L(@"Keep current", @"維持"),L(@"Off", @"オフ"),@"2×",@"4×",@"8×"]},
      @{@"key":@"shadow", @"title":L(@"Shadow resolution", @"影の解像度"), @"values":@[@-1,@512,@1024,@2048,@4096]},
      @{@"key":@"shadowDistance", @"title":L(@"Shadow distance", @"影の距離"), @"values":@[@-1,@1500,@2000,@3000,@6000,@8000]},
      @{@"key":@"grass", @"title":L(@"Grass distance", @"草の表示距離"), @"values":@[@-1,@0,@1000,@3000,@6000,@9000]},
      @{@"key":@"objects", @"title":L(@"Object distance multiplier", @"物体の表示距離倍率"), @"values":@[@-1,@2.5,@5,@8,@12,@15]},
      @{@"key":@"water", @"title":L(@"Landscape reflections on water", @"水面への風景反射"), @"values":@[@-1,@0,@1], @"labels":@[L(@"Keep current", @"維持"),L(@"Off", @"省略"),L(@"On", @"表示")]},
      @{@"key":@"decals", @"title":L(@"Decals", @"血痕・着弾跡"), @"values":@[@-1,@0,@1], @"labels":@[L(@"Keep current", @"維持"),L(@"Off", @"オフ"),L(@"On", @"オン")]}
    ];
}
/* Lightweight mode: its own row, deliberately not part of graphicsRows() (the presets map
 * that list by position). It never writes the game's ini files; see lightweight_core.h. */
static NSDictionary *lightweightRow(void) {
    return @{@"key":@"lightweight", @"title":L(@"Lightweight mode", @"軽量モード"), @"values":@[@0,@1,@2,@3], @"default":@0,
        @"labels":@[L(@"Off", @"オフ"),L(@"Light", @"軽量"),L(@"Lighter", @"さらに軽量"),L(@"Maximum (large quality loss)", @"最大限（画質が大きく下がる）")]};
    /* The old fifth step (Maximum + experimental) is removed from the screen: on a device it froze the game
     * after loading (2026-11-29). The core still knows mode 4 and its trial keys (lightweight_core.c) so the
     * cause can be bisected, but nothing here can select it. */
}
/* Fewer cells loaded around the player (uGridsToLoad 3): its own opt-in row, independent of lightweight mode. */
static NSDictionary *gridsRow(void) {
    return @{@"key":@"grids", @"title":L(@"Load fewer cells (experimental)", @"読み込む範囲を狭める（試験）"), @"values":@[@0,@1], @"default":@0,
        @"labels":@[L(@"Off", @"オフ"),L(@"On (3 cells)", @"オン（3マス）")]};
}
static NSArray<NSDictionary *> *shaderRows(void) {
    NSArray *titles = @[L(@"Parallel shader preparation", @"シェーダー準備を並列化"),
        L(@"Prioritize gameplay preparation", @"プレイ中に必要な準備を優先"),
        L(@"Save cache while settings are open", @"設定画面でキャッシュを保存"),
        L(@"Keep shader cache in app storage", @"シェーダーキャッシュをアプリ内に保持"),
        L(@"Reuse cache after compatible updates", @"互換性のある更新後もキャッシュを再利用"),
        L(@"Separate waits for drawing preparation", @"描画の準備待ちを分ける"),
        L(@"CPU sampling for analysis (slightly slower)", @"CPU計測（解析用・少し重くなります）"),
        L(@"Pace frames to the display (experimental)", @"表示に合わせてフレームを出す（試験）")];
    NSMutableArray *rows = [NSMutableArray arrayWithCapacity:SKYRIM_SHADER_OPTION_COUNT];
    for (unsigned i = 0; i < SKYRIM_SHADER_OPTION_COUNT; ++i)
        [rows addObject:@{@"key":[NSString stringWithUTF8String:skyrim_shader_option_key(i)],
            @"title":titles[i], @"values":@[@0,@1], @"default":@0,
            @"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")]}];
    return rows;
}
static NSString *renderTrialRequestPath(void) {
    return [profilePath stringByAppendingPathComponent:@"render-720p-next-launch"];
}
static NSString *renderAttemptPath(void) {
    return [profilePath stringByAppendingPathComponent:@"render-before-first-frame"];
}
void skyrim_mobile_initialize(const char *profile) {
    NSCAssert(NSThread.isMainThread, @"mobile startup must run on main");
    /* UIKit exports this value; it is not a C constant initializer. Set it on
     * the main thread before creating the overlay and its lifecycle observers. */
    static dispatch_once_t cacheInitialization;
    dispatch_once(&cacheInitialization, ^{
        cacheBackgroundTask = UIBackgroundTaskInvalid;
        cacheCheckpointQueue = dispatch_queue_create("SkyrimIOS.shader-cache",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    });
    profilePath = [NSString stringWithUTF8String:profile];
    // Consume the request before starting the guest, including when that launch crashes.
    renderTrial720 = [NSFileManager.defaultManager removeItemAtPath:renderTrialRequestPath() error:NULL];
    renderRecovery = !renderTrial720 &&
        [NSFileManager.defaultManager fileExistsAtPath:renderAttemptPath()];
    if (renderTrial720) skyrim_ios_stage("render-trial-consumed");
    if (renderRecovery) skyrim_ios_stage("render-recovery");
    id saved = [NSUserDefaults.standardUserDefaults objectForKey:@"mobile-settings-v1"];
    settings = [NSMutableDictionary dictionary];
    if (!saved) settings[@"language"] = @(SKPreferredUILanguage(NSLocale.preferredLanguages));
    if ([saved isKindOfClass:NSDictionary.class])
        for (NSString *key in saved)
            if ([key isKindOfClass:NSString.class] && [saved[key] isKindOfClass:NSNumber.class] && isfinite([saved[key] doubleValue])) settings[key] = saved[key];
    for (NSDictionary *row in graphicsRows()) {
        NSNumber *choice = settings[row[@"key"]];
        if (choice && ![row[@"values"] containsObject:choice]) [settings removeObjectForKey:row[@"key"]];
    }
    for (NSDictionary *row in shaderRows()) {
        NSNumber *choice = settings[row[@"key"]];
        if (choice && ![row[@"values"] containsObject:choice]) [settings removeObjectForKey:row[@"key"]];
    }
    if (![lightweightRow()[@"values"] containsObject:@(value(@"lightweight",0))]) [settings removeObjectForKey:@"lightweight"];
    if (![gridsRow()[@"values"] containsObject:@(value(@"grids",0))]) [settings removeObjectForKey:@"grids"];
    if (![fpsChoices() containsObject:@(value(@"fps",0))]) [settings removeObjectForKey:@"fps"];
    int customWidth, customHeight;
    if (!customRenderSize(settings, &customWidth, &customHeight)) clearCustomRenderSize();
    if (![SKUILanguageChoices() containsObject:@(value(@"language",0))]) [settings removeObjectForKey:@"language"];
    if (![@[@0,@1,@(SKYRIM_GAME_ARABIC)] containsObject:@(value(@"game_text",0))])
        [settings removeObjectForKey:@"game_text"];
    if (![@[@0,@1] containsObject:@(value(@"game_voices",0))]) [settings removeObjectForKey:@"game_voices"];
    if (![@[@-1,@0,@1] containsObject:@(value(@"autosave",-1))]) [settings removeObjectForKey:@"autosave"];
    persist(); startup = [settings copy];
#ifdef SKYRIM_IOS_ENB
    // The swapchain reads this once while creating its presentation shaders.
    setenv("SKYRIM_TRIAL_PRESENT_GRADE", [startup[@"displayGrade"] isEqual:@1] ? "1" : "0", 1);
#endif
    skyrim_mods_mesh_startup_settings(&startupMeshLevel, &startupMeshMerge);
    logDiagnosticSettings();
    iniCount = 0;
    const char *section, *key, *setting;
    const double autosave = startup[@"autosave"] ? [startup[@"autosave"] doubleValue] : -1;
    for (unsigned i = 0; skyrim_autosave_ini(autosave, i, &section, &key, &setting); ++i)
        integerINI(section, key, setting[0] == '1');
    struct { const char *option, *section, *key; int integer; } map[] = {
        {"texture","Display","iTexMipMapSkip",1}, {"anisotropy","Display","iMaxAnisotropy",1},
        {"fxaa","Display","bFXAAEnabled",1}, {"msaa","Display","iMultiSample",1},
        {"shadow","Display","iShadowMapResolution",1}, {"shadowDistance","Display","fShadowDistance",0},
        {"grass","Grass","fGrassStartFadeDistance",0}, {"objects","LOD","fLODFadeOutMultObjects",0},
        {"objects","LOD","fLODFadeOutMultActors",0}, {"objects","LOD","fLODFadeOutMultItems",0},
        {"water","Water","bReflectLODLand",1}, {"water","Water","bReflectLODObjects",1},
        {"water","Water","bReflectLODTrees",1}, {"decals","Decals","bDecals",1},
        {"decals","Decals","bSkinnedDecals",1}
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i) {
        NSNumber *v = startup[[NSString stringWithUTF8String:map[i].option]];
        if (!v || v.doubleValue < 0) continue;
        if (map[i].integer) integerINI(map[i].section,map[i].key,v.doubleValue);
        else addINI(map[i].section,map[i].key,v.doubleValue);
    }
    if (startup[@"texture"] && [startup[@"texture"] intValue] >= 0)
        integerINI("Display", "iTexMipMapMinimum", 0);
    if (startup[@"decals"] && [startup[@"decals"] intValue] >= 0) {
        int enabled = [startup[@"decals"] intValue] != 0;
        integerINI("Display","iMaxDecalsPerFrame",enabled ? 30 : 0);
        integerINI("Display","iMaxSkinDecalsPerFrame",enabled ? 10 : 0);
        integerINI("Decals","uMaxDecals",enabled ? 100 : 0);
        integerINI("Decals","uMaxSkinDecals",enabled ? 50 : 0);
        integerINI("Decals","uMaxSkinDecalPerActor",enabled ? 20 : 0);
    }
    /* Lightweight mode runs only after the explicit overrides above are complete and unchanged.
     * It never edits an ini file: the game's reads are lowered at read time (lightweight_core.c).
     * When it is on it takes priority over the graphics rows and presets (build 46); with
     * it off nothing below this point has any effect. */
    NSNumber *lightweight = startup[@"lightweight"];
    skyrim_light_set_mode([lightweight isKindOfClass:NSNumber.class] && lightweight.intValue >= 0 && lightweight.intValue <= 3 ? lightweight.intValue : 0);
    NSNumber *grids = startup[@"grids"];
    skyrim_light_set_grids([grids isKindOfClass:NSNumber.class] && grids.intValue == 1);
}
int skyrim_mobile_wants_arabic_game_text(void) {
    return [startup[@"game_text"] unsignedIntValue] == SKYRIM_GAME_ARABIC;
}

static BOOL applyGameLanguageProfile(const char *gameDirectory) {
    NSString *folder = [profilePath stringByAppendingPathComponent:@"Documents/My Games/Skyrim"];
    char profileFile[PATH_MAX], defaultFile[PATH_MAX];
    SkyrimGameIniSource origin = skyrim_game_language_plan_profile(gameDirectory,
        folder.fileSystemRepresentation, &gameLanguage, profileFile, defaultFile, sizeof profileFile);
    if (origin == SKYRIM_PROFILE_INI_ERROR) return NO;
    if (origin == SKYRIM_PROFILE_INI_DEFERRED) return YES;
    BOOL exists = origin == SKYRIM_PROFILE_INI_EXISTING;
    NSString *target = [NSString stringWithUTF8String:profileFile];
    NSString *sourcePath = exists ? target : [NSString stringWithUTF8String:defaultFile];
    NSFileManager *fm = NSFileManager.defaultManager;
    NSError *error = nil;
    NSDictionary *attributes = [fm attributesOfItemAtPath:sourcePath error:&error];
    if (!attributes || ![attributes[NSFileType] isEqual:NSFileTypeRegular] ||
        [attributes[NSFileSize] unsignedLongLongValue] > 1024 * 1024) return NO;
    NSData *source = [NSData dataWithContentsOfFile:sourcePath options:0 error:&error];
    if (!source) return NO;
    size_t count = 0;
    char *bytes = skyrim_game_language_ini(source.length ? source.bytes : "", source.length, gameLanguage, &count);
    if (!bytes) return NO;
    NSData *updated = [NSData dataWithBytesNoCopy:bytes length:count freeWhenDone:YES];
    if ((!exists || ![source isEqualToData:updated]) &&
        (![fm createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:&error] ||
         ![updated writeToFile:target options:NSDataWritingAtomic error:&error])) return NO;
    return YES;
}
int skyrim_mobile_prepare_game_language(const char *gameDirectory, unsigned arabicMod) {
    NSCAssert(NSThread.isMainThread, @"game language is selected before guest startup");
    skyrim_game_language_probe(gameDirectory, &gameLanguagePacks);
    gameLanguage = skyrim_game_language_select([startup[@"game_text"] unsignedIntValue],
        [startup[@"game_voices"] unsignedIntValue], gameLanguagePacks, arabicMod);
    // Choosing only the app's display language leaves the game's profile untouched.
    BOOL explicitSelection = startup[@"game_text"] != nil || startup[@"game_voices"] != nil;
    gameLanguagePrepared = !explicitSelection || applyGameLanguageProfile(gameDirectory);
    fprintf(stderr, "IOS_GAME_LANGUAGE requested_text=%u text=%u text_reason=%u requested_voices=%u voices=%u voices_reason=%u\n",
        gameLanguage.requested_text, gameLanguage.text, gameLanguage.text_reason,
        gameLanguage.requested_voices, gameLanguage.voices, gameLanguage.voices_reason);
    if (gameLanguage.arabic_mod != SKYRIM_ARABIC_MOD_OFF)
        fprintf(stderr, "IOS_ARABIC_MOD status=%u applied=%u\n", gameLanguage.arabic_mod,
            (unsigned)(gameLanguagePrepared && gameLanguage.arabic_mod == SKYRIM_ARABIC_MOD_READY));
    return gameLanguagePrepared;
}
int skyrim_mobile_uses_arabic_game_text(void) {
    return gameLanguagePrepared && gameLanguage.arabic_mod == SKYRIM_ARABIC_MOD_READY;
}
#ifdef SKYRIM_IOS_CLASSIC_SKSE
const char *skyrim_mobile_classic_text_language(void) {
    if (!gameLanguagePrepared || (!startup[@"game_text"] && !startup[@"game_voices"])) return NULL;
    return gameLanguage.text == SKYRIM_GAME_JAPANESE ? "JAPANESE" : "ENGLISH";
}

int skyrim_mobile_classic_game_language(unsigned *text, unsigned *voices) {
    if (!text || !voices || !skyrim_mobile_classic_text_language()) return 0;
    *text = gameLanguage.text;
    *voices = gameLanguage.voices;
    return 1;
}
#endif

static NSString *gameLanguageFallback(void) {
    if (!gameLanguagePrepared) return nil;
    if (gameLanguage.arabic_mod == SKYRIM_ARABIC_MOD_UNAVAILABLE)
        return L(@"Arabic text is unavailable in this profile or session. Enable the Arabic MOD and restart.",
                 @"今回はアラビア語を利用できません。このプロファイルでアラビア語MODをオンにして、通常起動してください。");
    if (gameLanguage.arabic_mod == SKYRIM_ARABIC_MOD_OVERRIDDEN)
        return L(@"The Arabic MOD has missing or overwritten files. Move it last in MOD order or import the original RAR again.",
                 @"アラビア語MODのファイルが不足しているか、別のMODに上書きされています。MOD一覧で最後に移動するか、元のRARを取り込み直してください。");
    if (gameLanguage.arabic_mod == SKYRIM_ARABIC_MOD_NEEDS_INI)
        return L(@"Could not apply Arabic text settings. Copy Skyrim_default.ini next to TESV_unpacked.exe and restart.",
                 @"アラビア語の設定を適用できませんでした。TESV_unpacked.exeと同じ場所にSkyrim_default.iniをコピーして、再起動してください。");
    if (gameLanguage.text_reason == SKYRIM_GAME_MISSING_DEFAULT_INI ||
        gameLanguage.voices_reason == SKYRIM_GAME_MISSING_DEFAULT_INI)
        return L(@"English is in use. Copy Skyrim_default.ini next to TESV_unpacked.exe in this app’s Skyrim folder, then restart to apply your language settings.",
                 @"今回は英語を使用します。選んだ言語を反映するには、このアプリの「Skyrim」フォルダでTESV_unpacked.exeと同じ場所にSkyrim_default.iniをコピーし、起動し直してください。");
    if (gameLanguage.text_reason && gameLanguage.voices_reason)
        return L(@"Japanese text and voices are not ready. English is in use. Install a complete, supported Japanese pack and restart.",
                 @"日本語のテキスト・音声を利用できないため英語で起動しました。対応する日本語パックを導入して再起動してください。");
    if (gameLanguage.text_reason)
        return L(@"The Japanese text pack is missing or incomplete. English text is in use.",
                 @"日本語テキストのパックが未導入または不完全なため、英語で表示しています。");
    if (gameLanguage.voices_reason)
        return L(@"Japanese voices are not ready. English voices are in use.",
                 @"日本語音声を利用できないため、英語音声で再生しています。");
    return nil;
}
/* ---- Classic MOD plugins ------------------------------------------------- */
static NSArray<NSDictionary *> *modPlugins;
static NSString *modGamePath;
typedef enum {
    SKModNoticeNone,
    SKModNoticeNoMemory,
    SKModNoticePublishFailed,
    SKModNoticeDlcReadFailed,
    SKModNoticeBlocked
} SKModNoticeKind;
typedef struct {
    SKModNoticeKind kind;
    unsigned blockedCount;
} SKModNotice;
static SKModNotice modNotice;

/* Keep the launch finding even if the language changes in Settings. */
static NSString *modNoticeText(void) {
    switch (modNotice.kind) {
    case SKModNoticeNoMemory:
        return L(@"Not enough memory to read the MOD list.", @"メモリ不足のためMODの一覧を読めませんでした。");
    case SKModNoticePublishFailed:
        return L(@"Could not update the MOD list. The previous list is in use.", @"MODの一覧を更新できなかったため、前回の設定で起動しました。");
    case SKModNoticeDlcReadFailed:
        return L(@"Could not read the previous DLC choices. The current plugin list is in use.",
                 @"以前のDLC設定を確認できなかったため、現在のプラグイン一覧を使用します。");
    case SKModNoticeBlocked:
        return [NSString stringWithFormat:L(@"%u MOD file(s) could not be loaded. See Settings > MOD.", @"%u個のMODを読み込めませんでした。設定の「MOD」で理由を確認できます。"), modNotice.blockedCount];
    case SKModNoticeNone:
        break;
    }
    return nil;
}
static int readPluginHeader(NSString *path, SkyrimPluginHeader *header) {
    memset(header, 0, sizeof *header);
    FILE *f = fopen(path.fileSystemRepresentation, "rb");
    if (!f) return SKYRIM_PLUGIN_HEADER_TRUNCATED;
    unsigned char first[8];
    size_t got = fread(first, 1, sizeof first, f);
    size_t need = skyrim_plugin_header_size(first, got);
    int status;
    if (got < sizeof first) status = SKYRIM_PLUGIN_HEADER_TRUNCATED;
    else if (memcmp(first, "TES4", 4)) status = SKYRIM_PLUGIN_HEADER_NOT_TES4;
    else if (!need) status = SKYRIM_PLUGIN_HEADER_TOO_LARGE;
    else {
        unsigned char *bytes = malloc(need);
        if (!bytes) status = SKYRIM_PLUGIN_HEADER_NO_MEMORY;
        else {
            memcpy(bytes, first, sizeof first);
            size_t rest = fread(bytes + sizeof first, 1, need - sizeof first, f);
            status = skyrim_plugin_parse_header(bytes, sizeof first + rest, header);
            free(bytes);
        }
    }
    fclose(f);
    return status;
}
/* Keep the dependency snapshot independent of the UI language and of edits
 * made after launch. A TES4 MAST field is a byte string, not necessarily
 * UTF-8, and cannot be boxed into an Objective-C collection unconditionally. */
static NSDictionary *modRequirementFiles(NSArray *rows, NSSet<NSString *> *unavailable) {
    NSMutableDictionary *files = [NSMutableDictionary dictionaryWithCapacity:rows.count];
    for (NSDictionary *row in rows) {
        NSString *name = row[@"name"];
        if (!skyrim_plugin_name_valid(name.UTF8String)) continue;
        NSString *key = name.lowercaseString;
        /* The load order resolver uses the first same-name entry. */
        if (!files[key]) files[key] = row;
    }
    /* Present but unreadable entries only fill names absent from the resolver. */
    for (NSString *key in unavailable) {
        if (!files[key]) files[key] = @{@"state":@(SKYRIM_PLUGIN_UNREADABLE)};
    }
    return files;
}

static NSDictionary *modRequirementSnapshot(const SkyrimPluginHeader *header,
                                           NSDictionary<NSString *, NSDictionary *> *files,
                                           int wrongTypeAt) {
    NSMutableArray *missing = [NSMutableArray array], *off = [NSMutableArray array];
    NSMutableArray *blocked = [NSMutableArray array], *wrongType = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    BOOL invalid = NO, more = NO;
    const char *name = header->masters;
    for (unsigned i = 0; i < header->master_count; ++i) {
        const char *current = name;
        name += strlen(current) + 1;
        if (skyrim_plugin_is_base(current)) continue;
        if (!skyrim_plugin_name_valid(current)) { invalid = YES; continue; }
        NSString *display = @(current), *key = display.lowercaseString;
        NSDictionary *file = files[key];
        SkyrimPluginState state = [file[@"state"] intValue];
        NSMutableArray *group = nil;
        /* A master initially rejected for depending on an ESP keeps that
         * reason even when the ESP subsequently fails its own requirements. */
        if ((int)i == wrongTypeAt) group = wrongType;
        else if (!file) group = missing;
        else if (state == SKYRIM_PLUGIN_OFF) group = off;
        else if (state != SKYRIM_PLUGIN_LOAD) group = blocked;
        else if ((header->flags & 1) && ![file[@"master"] boolValue]) group = wrongType;
        if (!group || [seen containsObject:key]) continue;
        if (seen.count == 8) { more = YES; break; }
        [seen addObject:key];
        [group addObject:display];
    }
    return @{@"missing":missing, @"off":off, @"blocked":blocked,
             @"wrongType":wrongType, @"invalid":@(invalid), @"more":@(more)};
}

/* Called before guest entry, or read-only when the player opens the list. */
static int scanModPlugins(BOOL publish, BOOL *skyuiListed) {
    const char *gameDirectory = modGamePath.fileSystemRepresentation;
    modPlugins = @[];
    if (skyuiListed) *skyuiListed = NO;
    int restored = 1;
    char resolved[PATH_MAX];
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *data = nil;
    if (gameDirectory && skyrim_plugin_child_path(gameDirectory, "Data", resolved, sizeof resolved) == 1)
        data = [NSString stringWithUTF8String:resolved];
    NSArray<NSString *> *files = data ? [fm contentsOfDirectoryAtPath:data error:NULL] : nil;
    if (!files) {
        fprintf(stderr, "IOS_MODS found=0 data_folder=0\n");
        if (publish) {
            skyrim_mods_plugin_list_failed();
            skyrim_mods_no_plugin_loaded();
        }
        return !publish || skyrim_plugin_apply_list(profilePath.fileSystemRepresentation, NULL, 0) == 0;
    }
    unsigned inheritedDlc = 0;
    int dlcError = skyrim_plugin_read_profile_dlc(profilePath.fileSystemRepresentation, &inheritedDlc);
    if (publish && dlcError) {
        skyrim_mods_plugin_list_failed();
        modNotice = (SKModNotice){SKModNoticeDlcReadFailed, 0};
        fprintf(stderr, "IOS_MODS dlc_choices_read=%d\n", dlcError);
        return 1;
    }
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    NSMutableSet<NSString *> *unavailable = nil;
    for (NSString *name in files) {
        NSString *ext = name.pathExtension.lowercaseString;
        if (!([ext isEqualToString:@"esp"] || [ext isEqualToString:@"esm"]) || skyrim_plugin_is_base(name.UTF8String)) continue;
        NSDictionary *attributes = [fm attributesOfItemAtPath:[data stringByAppendingPathComponent:name] error:NULL];
        if ([attributes[NSFileType] isEqual:NSFileTypeRegular]) {
            [names addObject:name];
        } else if (skyrim_plugin_name_valid(name.UTF8String)) {
            if (!unavailable) unavailable = [NSMutableSet set];
            [unavailable addObject:name.lowercaseString];
        }
    }
    const size_t count = names.count;
    SkyrimPluginHeader *headers = calloc(count ? count : 1, sizeof *headers);
    int *status = calloc(count ? count : 1, sizeof *status);
    if (!headers || !status) {
        if (publish) skyrim_mods_plugin_list_failed();
        free(headers); free(status);
        modNotice = (SKModNotice){SKModNoticeNoMemory, 0};
        return 1;
    }
    NSMutableDictionary<NSString *, NSNumber *> *index = [NSMutableDictionary dictionary];
    for (size_t i = 0; i < count; ++i) {
        status[i] = readPluginHeader([data stringByAppendingPathComponent:names[i]], &headers[i]);
        index[names[i]] = @(i);
    }
    /* User order first (exact names that still exist), then new files. */
    NSMutableArray<NSDictionary *> *rows = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    /* Saved names match case-insensitively: package files keep their own case. */
    NSMutableDictionary<NSString *, NSString *> *byLower = [NSMutableDictionary dictionary];
    for (NSString *name in names) byLower[name.lowercaseString] = name;
    for (NSDictionary *choice in skyrim_mods_launch_plugin_choices()) {
        NSString *name = byLower[[choice[@"name"] lowercaseString]];
        if (name && ![seen containsObject:name]) {
            [rows addObject:@{@"name":name, @"on":choice[@"on"]}]; [seen addObject:name];
        }
    }
    NSMutableArray<NSString *> *added = [NSMutableArray array];
    for (NSString *name in names) if (![seen containsObject:name]) [added addObject:name];
    [added sortUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
        size_t ia = index[a].unsignedLongValue, ib = index[b].unsignedLongValue;
        int ra = skyrim_plugin_default_rank(a.UTF8String, status[ia] == SKYRIM_PLUGIN_HEADER_OK && (headers[ia].flags & 1));
        int rb = skyrim_plugin_default_rank(b.UTF8String, status[ib] == SKYRIM_PLUGIN_HEADER_OK && (headers[ib].flags & 1));
        return ra != rb ? (ra < rb ? NSOrderedAscending : NSOrderedDescending) : [a caseInsensitiveCompare:b];
    }];
    for (NSString *name in added) {
        BOOL inherited = (skyrim_plugin_dlc_bit(name.UTF8String) & inheritedDlc) != 0;
        [rows addObject:@{@"name":name, @"on":@(inherited)}];
    }

    SkyrimPluginEntry *entries = calloc(rows.count ? rows.count : 1, sizeof *entries);
    size_t *order = calloc(rows.count ? rows.count : 1, sizeof *order);
    SkyrimPluginState *state = calloc(rows.count ? rows.count : 1, sizeof *state);
    int *problem = calloc(rows.count ? rows.count : 1, sizeof *problem);
    BOOL anyChoice = NO;
    size_t loaded = 0;
    int published = 0;
    if (entries && order && state && problem) {
        for (NSUInteger r = 0; r < rows.count; ++r) {
            size_t i = index[rows[r][@"name"]].unsignedLongValue;
            entries[r] = (SkyrimPluginEntry){names[i].UTF8String, [rows[r][@"on"] boolValue], status[i], &headers[i]};
            anyChoice |= entries[r].enabled;
        }
        loaded = skyrim_plugin_order(entries, rows.count, order, state, problem);
        if (publish) {
            published = skyrim_plugin_publish_order(profilePath.fileSystemRepresentation, entries, rows.count,
                                                    order, loaded, inheritedDlc) == 0;
            if (published && skyuiListed) {
                for (size_t i = 0; i < loaded; ++i) {
                    if (strcasecmp(entries[order[i]].name, "SkyUI.esp") == 0) {
                        *skyuiListed = YES;
                        break;
                    }
                }
            }
            if (!loaded) {
                restored = published;
                skyrim_mods_no_plugin_loaded();
            }
        }
        NSMutableArray<NSMutableDictionary *> *snapshot = [NSMutableArray arrayWithCapacity:rows.count];
        BOOL hasUnmetRequirements = NO;
        unsigned blocked = 0;
        for (NSUInteger r = 0; r < rows.count; ++r) {
            size_t i = index[rows[r][@"name"]].unsignedLongValue;
            BOOL isMaster = status[i] == SKYRIM_PLUGIN_HEADER_OK && (headers[i].flags & 1);
            NSMutableDictionary *row = [rows[r] mutableCopy];
            row[@"state"] = @(state[r]);
            row[@"master"] = @(isMaster);
            [snapshot addObject:row];
            if (state[r] == SKYRIM_PLUGIN_MISSING_MASTER || state[r] == SKYRIM_PLUGIN_MASTER_AFTER)
                hasUnmetRequirements = YES;
            if (entries[r].enabled && state[r] != SKYRIM_PLUGIN_LOAD) ++blocked;
        }
        if (hasUnmetRequirements) {
            NSDictionary *filesByName = modRequirementFiles(snapshot, unavailable);
            for (NSUInteger r = 0; r < rows.count; ++r) {
                if (state[r] == SKYRIM_PLUGIN_MISSING_MASTER || state[r] == SKYRIM_PLUGIN_MASTER_AFTER) {
                    int wrongTypeAt = state[r] == SKYRIM_PLUGIN_MASTER_AFTER ? problem[r] : -1;
                    snapshot[r][@"requirements"] = modRequirementSnapshot(entries[r].header, filesByName, wrongTypeAt);
                }
            }
        }
        modPlugins = snapshot;
        if (publish && !published)
            modNotice = (SKModNotice){SKModNoticePublishFailed, 0};
        else if (blocked)
            modNotice = (SKModNotice){SKModNoticeBlocked, blocked};
        fprintf(stderr, "IOS_MODS found=%lu enabled_loaded=%lu blocked=%u published=%d managed=%d\n",
            (unsigned long)rows.count, (unsigned long)loaded, blocked, published, (int)anyChoice);
    } else {
        modNotice = (SKModNotice){SKModNoticeNoMemory, 0};
    }
    if (publish && !published) skyrim_mods_plugin_list_failed();
    for (size_t i = 0; i < count; ++i) skyrim_plugin_header_free(&headers[i]);
    free(headers); free(status); free(entries); free(order); free(state); free(problem);
    return restored;
}
int skyrim_mobile_prepare_mods(const char *gameDirectory) {
    NSCAssert(NSThread.isMainThread, @"MOD selection is published before guest startup");
    modGamePath = gameDirectory ? [NSString stringWithUTF8String:gameDirectory] : nil;
    modPlugins = nil;
    modNotice = (SKModNotice){SKModNoticeNone, 0};
    BOOL *skyuiResult = NULL;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    BOOL skyuiListed = NO;
    skyuiResult = &skyuiListed;
#endif
    int prepared = skyrim_mods_manages_plugins() ? scanModPlugins(YES, skyuiResult) :
        skyrim_plugin_apply_list(profilePath.fileSystemRepresentation, NULL, 0) == 0;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    if (prepared) return skyrim_mods_prepare_skyui_trial(skyuiListed, modGamePath);
#endif
    return prepared;
}
static NSString *modStateText(NSDictionary *row) {
    switch ([row[@"state"] intValue]) {
    case SKYRIM_PLUGIN_LOAD: return L(@"Loaded", @"読み込み済み");
    case SKYRIM_PLUGIN_OFF: return L(@"Off", @"オフ");
    case SKYRIM_PLUGIN_UNREADABLE: return L(@"Unreadable: not a classic (LE) plugin?", @"読めません（LE用ではない可能性）");
    case SKYRIM_PLUGIN_BAD_NAME: return L(@"Rename using English letters and digits only", @"ファイル名を半角英数字に変えてください");
    case SKYRIM_PLUGIN_DUPLICATE: return L(@"Same name exists with different capitals", @"大文字・小文字だけ違う同名ファイルがあります");
    case SKYRIM_PLUGIN_MISSING_MASTER:
    case SKYRIM_PLUGIN_MASTER_AFTER: {
        NSDictionary *requirements = row[@"requirements"];
        NSMutableArray<NSString *> *lines = [NSMutableArray array];
        NSArray *labels = @[L(@"Missing from this profile · %@", @"このプロファイルにありません · %@"),
                            L(@"Switched off · %@", @"オフになっています · %@"),
                            L(@"Could not load · %@", @"読み込めなかった前提 · %@"),
                            L(@"ESM requires an ESP · %@", @"ESMがESPを参照しています · %@")];
        NSArray *keys = @[@"missing", @"off", @"blocked", @"wrongType"];
        for (NSUInteger i = 0; i < keys.count; ++i) {
            NSArray *names = requirements[keys[i]];
            if (names.count) [lines addObject:[NSString stringWithFormat:labels[i], [names componentsJoinedByString:@", "]]];
        }
        if ([requirements[@"invalid"] boolValue])
            [lines addObject:L(@"A required plugin has an unsupported filename.", @"対応していないファイル名の前提プラグインがあります。")];
        if ([requirements[@"more"] boolValue])
            [lines addObject:L(@"Additional requirements are unavailable.", @"ほかにも読み込めない前提があります。")];
        return [lines componentsJoinedByString:@"\n"];
    }
    case SKYRIM_PLUGIN_CYCLE: return L(@"Circular requirement", @"互いに必要としあっています");
    case SKYRIM_PLUGIN_LIMIT: return L(@"Over the 253-plugin limit", @"253個の上限を超えています");
    }
    return @"";
}

int skyrim_mobile_verbose(void) { return [startup[@"verbose"] boolValue]; }
int skyrim_mobile_shader_option(unsigned option) {
    const char *key = skyrim_shader_option_key(option);
    return key && skyrim_shader_option_enabled([startup[[NSString stringWithUTF8String:key]] doubleValue]);
}
void skyrim_mobile_render_size(int *width, int *height) {
    /* The app supports landscape only. SDL can report portrait extents
     * before the scene rotates, but the guest keeps its startup back buffer. */
    skyrim_mobile_landscape_size(width, height);
    int selected = renderTrial720 ? trialHeight : [startup[@"resolution"] intValue];
    int customWidth = 0, customHeight = 0;
    const BOOL custom = !renderTrial720 && customRenderSize(startup, &customWidth, &customHeight);
    const int cap = skyrim_light_render_height_cap();
    const int requested = custom ? customHeight : selected;
    const int target = cap && requested > cap ? cap : requested;
    if (!selected && !custom && !cap) return;
    int w = 0, h = 0;
    if (renderRecovery || !skyrim_ios_window_pixel_size(&w, &h)) {
        w = *width;
        h = *height;
    }
    if (!selected && !custom) {
        /* Keep the user's lower sizes when no explicit render size was chosen.
         * Only the game's INI reads are capped in this mode. */
        int capWidth, capHeight;
        if (skyrim_mobile_choose_render_size(w, h, cap, &capWidth, &capHeight))
            skyrim_light_set_render_size_cap(capWidth, capHeight);
        return;
    }
    if (custom && !renderRecovery) {
        skyrim_mobile_landscape_size(&w, &h);
        if (!skyrim_mobile_fit_custom_size(customWidth, customHeight, w, MIN(h, target), &renderWidth, &renderHeight)) return;
    } else if (!custom && !skyrim_mobile_choose_render_size(w, h, target, &renderWidth, &renderHeight)) return;

    const BOOL needsMarker = !renderRecovery && (custom || renderWidth > *width || renderHeight > *height);
    if (needsMarker) {
        renderAttempt = [[NSData data] writeToFile:renderAttemptPath() options:NSDataWritingAtomic error:NULL];
        if (!renderAttempt) skyrim_ios_stage("render-marker-unavailable");
    }
    if ((custom && renderRecovery) || (needsMarker && !renderAttempt)) {
        // Use the startup window aspect ratio and fit inside both requested
        // dimensions. Keeping only the requested height could increase pixels.
        const BOOL fitted = custom
            ? skyrim_mobile_fit_custom_size(*width, *height, customWidth, target, &renderWidth, &renderHeight)
            : skyrim_mobile_choose_render_size(*width, *height, target, &renderWidth, &renderHeight);
        if (!fitted) renderWidth = renderHeight = 0;
    }
    if (custom)
        fprintf(stderr, "IOS_RENDER_CUSTOM schema=1 request=%dx%d width=%d height=%d recovery=%u\n",
                customWidth, customHeight, renderWidth, renderHeight, (unsigned)renderRecovery);
    else
        fprintf(stderr, "IOS_RENDER_CHOICE schema=1 request=%d width=%d height=%d recovery=%u\n",
                selected, renderWidth, renderHeight, (unsigned)renderRecovery);
    if (renderTrial720)
        fprintf(stderr, "IOS_RENDER_TRIAL requested=%d width=%d height=%d\n",
                trialHeight, renderWidth, renderHeight);
    fflush(stderr);
}
int skyrim_mobile_render_override(int *width, int *height) {
    if (!renderWidth || !renderHeight) return 0;
    *width = renderWidth;
    *height = renderHeight;
    return 1;
}
int skyrim_mobile_graphics_changed(void) { return iniCount != 0; }
int skyrim_mobile_ini(unsigned index, const char **section, const char **key, const char **out) {
    /* Called once at startup, before the translated entry and its threads. */
    static int initialized;
    if (!initialized) {
        initialized = 1;
        fprintf(stderr,"IOS_GRAPHICS override_count=%u resolution=%dx%d lightweight=%d\n",iniCount,renderWidth,renderHeight,skyrim_light_mode());
    }
    if (index >= iniCount) return 0;
    *section = ini[index].section; *key = ini[index].key; *out = ini[index].value;
    return 1;
}
void skyrim_mobile_frame(void) { __atomic_add_fetch(&frameCount,1,__ATOMIC_RELAXED); }

@class SKOverlay;
static SKOverlay *overlay;
/* Reasons the game is paused for a menu (SKYRIM_MENU_PAUSE_* flags). */
static unsigned menuPauseReasons;
#ifdef SKYRIM_IOS_MOD_HOOKS
static BOOL focusAvailable(void) { return skyrim_menu_focus_app_available(); }
static uint64_t focusTouchToken(void) { return skyrim_menu_focus_touch_token(); }
static void postFocus(uint64_t token, double x, double y) { skyrim_menu_focus_touch_post(token, x, y); }
static void cancelFocus(void) { skyrim_menu_focus_touch_cancel(); }
#else
static BOOL focusAvailable(void) { return NO; }
static uint64_t focusTouchToken(void) { return 0; }
static void postFocus(uint64_t token, double x, double y) { (void)token; (void)x; (void)y; }
static void cancelFocus(void) {}
#endif
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_IOS_TOUCH_MENU_FIXTURE)
static const NSInteger touchSettingRows = 7;
static SkyrimTouchMenu touchMenuState(void) { return skyrim_loading_menu_touch_state(); }
#else
static const NSInteger touchSettingRows = 6;
static SkyrimTouchMenu touchMenuState(void) { return (SkyrimTouchMenu){0}; }
#endif
@interface SKPadControl : UIView
@property(nonatomic) NSInteger code;
@property(nonatomic,copy) NSString *caption;
@property(nonatomic,strong) UIImage *symbol;
@property(nonatomic,strong) UIImage *menuSymbol;
@property(nonatomic) BOOL menuStyle;
@property(nonatomic,strong) UITouch *finger;
@property(nonatomic) BOOL editing;
@property(nonatomic) CGPoint stick;
@end
@interface SKOverlay : UIView
@property(nonatomic,strong) NSMutableArray<SKPadControl *> *controls;
@property(nonatomic,strong) NSMutableDictionary *positions;
@property(nonatomic,strong) UITouch *lookFinger;
@property(nonatomic) CGPoint lookPoint;
@property(nonatomic) CGPoint touchOrigin;
@property(nonatomic) uint64_t focusToken;
@property(nonatomic) CGFloat tapMovement;
@property(nonatomic) NSTimeInterval lookTime;
@property(nonatomic) BOOL editing;
@property(nonatomic) uint32_t touchMenus;
@property(nonatomic) BOOL touchMenusEnabled, listNavigation, showCompactPad;
@property(nonatomic) BOOL controllerControlsHidden;
@property(nonatomic,strong) UILabel *hud;
@property(nonatomic,strong) UILabel *notice;
@property(nonatomic) NSTimeInterval noticeUntil;
@property(nonatomic,strong) UIButton *settingsButton;
@property(nonatomic,strong) UIButton *saveButton;
@property(nonatomic,strong) UIButton *keyboardButton;
@property(nonatomic,strong) UIButton *menuPadButton;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
@property(nonatomic,strong) UIButton *appearanceButton;
@property(nonatomic,strong) UIButton *appearanceOptions;
@property(nonatomic,weak) UINavigationController *appearanceNavigation;
@property(nonatomic) uint64_t appearanceReviewGeneration;
@property(nonatomic) enum SkyrimEceEntry appearanceEntry;
@property(nonatomic) BOOL appearanceSetup;
#ifdef SKYRIM_ECE_CAMERA_UI
@property(nonatomic) SkyrimEceView cameraMenuOwner;
#endif
- (void)updateAppearanceEntry;
#endif
@property(nonatomic,strong) NSDictionary *saveBaseline;
@property(nonatomic) NSTimeInterval saveDeadline;
- (void)clearInput;
- (void)message:(NSString *)text;
- (void)openSettings;
- (void)beginLayout;
- (void)endLayout;
- (void)refreshLanguage;
- (void)updateTouchMenu;
- (void)updateControllerOverlay;
- (BOOL)compactMenu;
- (void)logLayout;
@end

@implementation SKPadControl
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        self.backgroundColor=UIColor.clearColor; self.opaque=NO;
        self.multipleTouchEnabled=YES; self.exclusiveTouch=NO;
        self.isAccessibilityElement=YES;
    }
    return self;
}
- (void)drawRect:(CGRect)rect {
    UIImage *symbol=self.menuStyle && self.menuSymbol ? self.menuSymbol : self.symbol;
    CGRect circle=CGRectInset(self.bounds,2,2);
    UIBezierPath *path=[UIBezierPath bezierPathWithRoundedRect:circle cornerRadius:self.code==SKYRIM_PAD_MOVE ? self.bounds.size.width/2 : 14];
    [[UIColor colorWithWhite:self.finger ? 0.45 : 0.08 alpha:0.78] setFill]; [path fill];
    [[UIColor colorWithWhite:1 alpha:self.editing ? 1 : 0.65] setStroke]; path.lineWidth=self.editing ? 2.5 : 1; [path stroke];
    if (self.code==SKYRIM_PAD_MOVE) {
        CGFloat size=self.bounds.size.width*0.4;
        CGPoint center=CGPointMake(CGRectGetMidX(self.bounds)+self.stick.x*self.bounds.size.width*.28,
                                  CGRectGetMidY(self.bounds)-self.stick.y*self.bounds.size.height*.28);
        [[UIColor colorWithWhite:0.85 alpha:0.65] setFill];
        [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(center.x-size/2,center.y-size/2,size,size)] fill];
    } else {
        const CGFloat badgeHeight=14;
        CGFloat side=MIN(self.bounds.size.width,self.bounds.size.height)*.48;
        if(symbol) {
            CGSize size=symbol.size;
            CGFloat scale=side/MAX(size.width,size.height);
            CGRect dst=CGRectMake((self.bounds.size.width-size.width*scale)/2,
                (self.bounds.size.height-badgeHeight-size.height*scale)/2+2,size.width*scale,size.height*scale);
            [symbol drawInRect:dst];
        }
        NSMutableParagraphStyle *style=[NSMutableParagraphStyle new]; style.alignment=NSTextAlignmentCenter;
        NSDictionary *attrs=@{NSFontAttributeName:[UIFont systemFontOfSize:symbol ? 10 : 18 weight:UIFontWeightSemibold],NSForegroundColorAttributeName:UIColor.whiteColor,NSParagraphStyleAttributeName:style};
        CGFloat y=symbol ? self.bounds.size.height-badgeHeight-3 : (self.bounds.size.height-22)/2;
        [self.caption drawInRect:CGRectMake(2,y,self.bounds.size.width-4,22) withAttributes:attrs];
    }
}
- (void)updateStick:(UITouch *)touch {
    CGPoint p=[touch locationInView:self]; CGFloat radius=self.bounds.size.width*.36;
    float x=(p.x-CGRectGetMidX(self.bounds))/radius, y=(CGRectGetMidY(self.bounds)-p.y)/radius;
    float length=hypotf(x,y); if (length>1) {x/=length;y/=length;}
    self.stick=CGPointMake(x,y); skyrim_mobile_move(x,y,clamp(value(@"deadzone",.10),0,.3));
    [self setNeedsDisplay];
}
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (self.editing || self.finger) return;
    self.finger=touches.anyObject;
    if (self.code==SKYRIM_PAD_MOVE) [self updateStick:self.finger]; else skyrim_mobile_button((unsigned)self.code,1);
    [self setNeedsDisplay];
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (!self.editing && self.code==SKYRIM_PAD_MOVE && self.finger && [touches containsObject:self.finger]) [self updateStick:self.finger];
}
- (void)finishTouches:(NSSet<UITouch *> *)touches cancelled:(BOOL)cancelled {
    if (!self.finger || ![touches containsObject:self.finger]) return;
    self.finger=nil;
    if (self.code==SKYRIM_PAD_MOVE) {self.stick=CGPointZero;skyrim_mobile_move(0,0,0);}
    else if (cancelled) skyrim_mobile_button_cancel((unsigned)self.code);
    else skyrim_mobile_button((unsigned)self.code,0);
    [self setNeedsDisplay];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    [self finishTouches:touches cancelled:NO];
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    [self finishTouches:touches cancelled:YES];
}
- (BOOL)accessibilityActivate {
    if (self.editing || self.hidden || self.code==SKYRIM_PAD_MOVE) return NO;
    skyrim_mobile_button_pulse((unsigned)self.code);
    return YES;
}
@end

typedef NS_ENUM(NSInteger, SKSettingsPage) {
    SKSettingsHome, SKSettingsMods, SKSettingsDisplay, SKSettingsInput,
    SKSettingsLanguageSaves, SKSettingsDiagnostics, SKSettingsAdvancedGraphics,
    SKSettingsAdvancedDiagnostics
};

static NSString *settingsTitle(SKSettingsPage page) {
    switch (page) {
    case SKSettingsMods: return L(@"Manage MODs", @"MODの管理");
    case SKSettingsDisplay: return L(@"Graphics & frame rate", @"画質とフレームレート");
    case SKSettingsInput: return L(@"Controls & layout", @"操作とボタン配置");
    case SKSettingsLanguageSaves: return L(@"Language & saves", @"言語とセーブ");
    case SKSettingsDiagnostics: return L(@"Diagnostics & benchmarks", @"診断とベンチマーク");
    case SKSettingsAdvancedGraphics: return L(@"Advanced graphics", @"画質の詳細設定");
    case SKSettingsAdvancedDiagnostics: return L(@"Advanced diagnostics", @"診断の詳細設定");
    case SKSettingsHome: return L(@"SkyrimIOS Settings", @"SkyrimIOS 設定");
    }
    return nil;
}

typedef NS_ENUM(NSInteger, SKSettingsGroup) {
    SKGroupPerformance, SKGroupQuality, SKGroupMonitoring, SKGroupRenderSize,
    SKGroupSurfaces, SKGroupWorld, SKGroupGraphicsTrials,
    SKGroupLayout, SKGroupMovement, SKGroupControllers, SKGroupReset,
    SKGroupAppLanguage, SKGroupGameLanguage, SKGroupSaving,
    SKGroupReports, SKGroupMeasurement, SKGroupDiagnosticTools,
    SKGroupRecording, SKGroupShaders
};

static NSArray<NSNumber *> *settingsSections(SKSettingsPage page) {
    switch (page) {
    case SKSettingsDisplay: return @[@(SKGroupPerformance), @(SKGroupQuality), @(SKGroupMonitoring), @(SKGroupRenderSize)];
    case SKSettingsAdvancedGraphics: return @[@(SKGroupSurfaces), @(SKGroupWorld), @(SKGroupGraphicsTrials)];
    case SKSettingsInput: return @[@(SKGroupLayout), @(SKGroupMovement), @(SKGroupControllers), @(SKGroupReset)];
    case SKSettingsLanguageSaves: return @[@(SKGroupAppLanguage), @(SKGroupGameLanguage), @(SKGroupSaving)];
    case SKSettingsDiagnostics: return @[@(SKGroupReports), @(SKGroupMeasurement), @(SKGroupDiagnosticTools)];
    case SKSettingsAdvancedDiagnostics: return @[@(SKGroupRecording), @(SKGroupShaders)];
    default: return @[];
    }
}

// These coordinates identify actions independently of their current position on screen.
static NSIndexPath *settingAction(NSInteger section, NSInteger row) {
    return [NSIndexPath indexPathForRow:row inSection:section];
}
static NSArray<NSIndexPath *> *settingsActions(NSInteger group) {
    switch (group) {
    case SKGroupPerformance:
        return @[settingAction(2,1), settingAction(0,0), settingAction(2,graphicsRows().count+1)];
    case SKGroupQuality:
        return @[settingAction(2,0), settingAction(10,SKSettingsAdvancedGraphics)];
    case SKGroupMonitoring:
        return @[settingAction(0,1), settingAction(0,2)];
    case SKGroupRenderSize: {
        NSInteger n=graphicsRows().count;
        return @[settingAction(2,n+4), settingAction(2,n+5), settingAction(2,n+3)];
    }
    case SKGroupSurfaces: {
        NSMutableArray *rows=[NSMutableArray arrayWithObjects:settingAction(2,2), settingAction(2,3),
                              settingAction(2,4), settingAction(2,5), nil];
#ifdef SKYRIM_IOS_ENB
        [rows addObject:settingAction(2,graphicsRows().count+6)];
#endif
        return rows;
    }
    case SKGroupWorld: {
        NSMutableArray *rows=[NSMutableArray array];
        NSInteger n=graphicsRows().count;
        for (NSInteger i=6; i<=n; ++i) [rows addObject:settingAction(2,i)];
        return rows;
    }
    case SKGroupGraphicsTrials:
        return @[settingAction(2,graphicsRows().count+2), settingAction(6,SKYRIM_SHADER_DISPLAY_SYNC)];
    case SKGroupLayout:
        return @[settingAction(3,0), settingAction(1,3), settingAction(1,4)];
    case SKGroupMovement:
        return @[settingAction(1,0), settingAction(1,1), settingAction(1,2)];
    case SKGroupControllers: {
        NSMutableArray *rows=[NSMutableArray arrayWithObject:settingAction(1,5)];
        if (touchSettingRows>6) [rows addObject:settingAction(1,6)];
        if (focusAvailable()) [rows addObject:settingAction(1,7)];
        return rows;
    }
    case SKGroupReset: return @[settingAction(3,1)];
    case SKGroupAppLanguage: return @[settingAction(5,0)];
    case SKGroupGameLanguage: return @[settingAction(5,1), settingAction(5,2)];
    case SKGroupSaving: return @[settingAction(4,0)];
    case SKGroupReports: return @[settingAction(7,2), settingAction(7,0)];
    case SKGroupMeasurement: return @[settingAction(9,0), settingAction(7,1)];
    case SKGroupDiagnosticTools: return @[settingAction(10,SKSettingsAdvancedDiagnostics)];
    case SKGroupRecording: return @[settingAction(0,3), settingAction(6,SKYRIM_SHADER_CPU_SAMPLE)];
    case SKGroupShaders: {
        NSMutableArray *rows=[NSMutableArray array];
        for (NSInteger i=0; i<SKYRIM_SHADER_CPU_SAMPLE; ++i) [rows addObject:settingAction(6,i)];
        return rows;
    }
    default: return @[];
    }
}

static NSString *settingsActionTitle(NSIndexPath *action) {
    switch (action.section) {
    case 2: {
        if (action.row==0) return L(@"Graphics preset", @"画質プリセット");
        NSInteger n=graphicsRows().count;
        if (action.row==n+3) return L(@"Try 720p once after restart", @"次の起動だけ720pを試す");
        if (action.row==n+4) return L(@"Current render size", @"現在の描画解像度");
        if (action.row==n+5) return L(@"Custom resolution", @"解像度を入力");
        break;
    }
    case 3: return action.row ? L(@"Reset control layout", @"配置を初期状態に戻す") : L(@"Edit control layout", @"ボタンをドラッグして配置");
    case 7: return @[L(@"Send diagnostics to PC", @"診断ログをPCへ送信"), L(@"Sample water rendering", @"水中描画を計測"),
                     L(@"Share diagnostic report", @"診断ファイルを共有")][action.row];
    case 9: return L(@"Run benchmark", @"ベンチマークを実行");
    case 10: return settingsTitle((SKSettingsPage)action.row);
    }
    return nil;
}

// Child controllers, document pickers and fullscreen sheets can cover settings.
// Only dismissing this presentation releases its lifecycle pause.
@interface SKSettingsNavigation : UINavigationController
@property(nonatomic) BOOL leavingSettings;
@end
@implementation SKSettingsNavigation
- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    self.leavingSettings = self.isBeingDismissed;
}
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    self.leavingSettings = NO;
}
- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    if (self.leavingSettings || self.isBeingDismissed) {
        self.leavingSettings = NO;
        skyrim_mobile_menu_pause(SKYRIM_MENU_PAUSE_SETTINGS, 0);
    }
}
@end

@interface SKSettings : UITableViewController
@property(nonatomic) SKSettingsPage page;
@property(nonatomic, copy) NSArray<NSNumber *> *sections;
@property(nonatomic, copy) NSArray<NSArray<NSIndexPath *> *> *sectionActions;
@property(nonatomic, copy) NSIndexPath *actionToReveal;
@property(nonatomic) BOOL sendingDiagnostics, preparingDiagnosticShare;
@property(nonatomic) NSUInteger shareRequest;
@property(nonatomic, copy) NSString *sendDiagnosticResult, *shareDiagnosticResult;
- (NSIndexPath *)visiblePathForAction:(NSIndexPath *)action;
- (void)revealSettingsAction:(NSIndexPath *)action;
- (NSDictionary *)row:(NSIndexPath *)action;
@end
static NSArray *presets(void) { return @[L(@"Minimal", @"最軽量"),L(@"Performance", @"パフォーマンス"),L(@"Balanced", @"バランス"),L(@"High", @"高画質"),L(@"Ultra", @"最高画質")]; }
static NSString *choiceLabel(NSDictionary *row, NSNumber *choice) {
    NSUInteger i=[row[@"values"] indexOfObject:choice];
    if (i!=NSNotFound && row[@"labels"]) return row[@"labels"][i];
    if (choice.doubleValue < 0) return L(@"Keep current", @"維持");
    return choice.stringValue;
}

/* Edit the next launch's profile while showing the list prepared for this launch. */
@interface SKMods : UITableViewController
@property(nonatomic, strong) NSDictionary *editor;
@property(nonatomic, strong) NSMutableArray<NSDictionary *> *choices;
@property(nonatomic, strong) NSSet<NSString *> *startupList;
@end
@implementation SKMods
- (void)viewDidLoad {
    [super viewDidLoad]; self.title=L(@"MOD", @"MOD");
    self.tableView.estimatedRowHeight=60; self.tableView.rowHeight=UITableViewAutomaticDimension;
    if (!modPlugins) scanModPlugins(NO, NULL);
    NSMutableSet<NSString *> *listed = [NSMutableSet set];
    for (NSString *name in skyrim_mobile_loaded_plugins()) [listed addObject:name.lowercaseString];
    self.startupList = listed;
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(pluginSelectionChanged:)
                                               name:@"SKModsChanged" object:nil];
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refreshChoices];
    [self.tableView reloadData];
}
- (void)pluginSelectionChanged:(NSNotification *)notification {
    (void)notification;
    if (self.editing || !self.viewIfLoaded.window) return;
    [self refreshChoices];
    [self.tableView reloadData];
}
- (void)refreshChoices {
    self.editor = skyrim_mods_plugin_editor_snapshot();
    NSDictionary<NSString *, NSString *> *available = self.editor[@"available"];
    NSMutableDictionary<NSString *, NSString *> *remaining = [available mutableCopy];
    self.choices = [NSMutableArray array];
    for (NSDictionary *choice in self.editor[@"choices"]) {
        NSString *key = [choice[@"name"] lowercaseString];
        NSString *name = remaining[key];
        if (!name) continue;
        [self.choices addObject:@{@"name":name, @"on":choice[@"on"]}];
        [remaining removeObjectForKey:key];
    }
    NSArray<NSString *> *added = [remaining.allValues sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
        int ra = skyrim_plugin_default_rank(a.UTF8String, [a.pathExtension.lowercaseString isEqualToString:@"esm"]);
        int rb = skyrim_plugin_default_rank(b.UTF8String, [b.pathExtension.lowercaseString isEqualToString:@"esm"]);
        return ra == rb ? [a caseInsensitiveCompare:b] : (ra < rb ? NSOrderedAscending : NSOrderedDescending);
    }];
    unsigned inheritedDlc = [self.editor[@"dlc"] unsignedIntValue];
    BOOL reorderable = self.choices.count + added.count >= 2;
    for (NSString *name in added) {
        unsigned bit = skyrim_plugin_dlc_bit(name.UTF8String);
        if (bit && ![self.editor[@"dlcReadable"] boolValue]) {
            [self.choices addObject:@{@"name":name}];
            reorderable = NO;
        } else {
            [self.choices addObject:@{@"name":name, @"on":@((bit & inheritedDlc) != 0)}];
        }
    }
    if (!reorderable) [self setEditing:NO animated:NO];
    self.navigationItem.rightBarButtonItem = reorderable
        ? [[UIBarButtonItem alloc] initWithTitle:self.editing ? L(@"Done", @"完了") : L(@"Reorder", @"並べ替え")
                                          style:UIBarButtonItemStylePlain target:self action:@selector(toggleReorder)]
        : nil;
}
- (void)toggleReorder {
    [self setEditing:!self.editing animated:YES];
    if (self.editing) {
        self.navigationItem.rightBarButtonItem.title = L(@"Done", @"完了");
    } else {
        [self refreshChoices];
        [self.tableView reloadData];
    }
}
- (void)persistChoices:(NSArray<NSDictionary *> *)rows {
    BOOL saved = skyrim_mods_commit_plugin_choices(self.editor[@"profile"], self.editor[@"choices"], rows);
    [self refreshChoices];
    [overlay message:saved ? L(@"MOD list saved. Save your game, then fully close and reopen the app.", @"MODの設定を保存しました。ゲーム内で保存し、アプリを完全終了して開き直すと反映します")
                           : L(@"Could not save the plugin changes. Check the current selection and try again.", @"プラグインの変更を保存できませんでした。現在の選択を確認してやり直してください。")];
}
- (NSInteger)numberOfSectionsInTableView:(UITableView *)table { return modPlugins.count || modNotice.kind != SKModNoticeNone ? 2 : 1; }
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    return section == 0 ? (NSInteger)MAX(self.choices.count, 1) : (NSInteger)modPlugins.count;
}
- (NSString *)tableView:(UITableView *)table titleForHeaderInSection:(NSInteger)section {
    return section == 0 ? [NSString stringWithFormat:L(@"Next launch · %@", @"次回起動 · %@"), self.editor[@"title"]]
                        : [NSString stringWithFormat:L(@"This launch · %@", @"今回の起動 · %@"), self.editor[@"runningTitle"]];
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    if (section) {
        return modNoticeText() ?:
            L(@"The startup list shows what was passed to the game.", @"起動時一覧はゲームに渡すために用意した構成を示します。");
    }
    return L(@"Import a classic Skyrim (2011/LE) package under Settings → MOD. Masters load first, followed by their dependents. The selection applies after restarting. Keep a separate save when trying a MOD.",
             @"「設定 → MOD」でSkyrim 2011年版（LE）用のパッケージを追加できます。必要なマスターを先に読み込みます。変更は次回起動時に反映されます。MODを試すときはセーブを分けてください。");
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)p {
    UITableViewCell *cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    cell.textLabel.numberOfLines=2; cell.detailTextLabel.numberOfLines=3;
    cell.detailTextLabel.textColor=UIColor.secondaryLabelColor;
    cell.selectionStyle=UITableViewCellSelectionStyleNone;
    if (p.section) {
        NSDictionary *row = modPlugins[p.row];
        NSString *name = row[@"name"];
        cell.textLabel.text = name;
        if (modNotice.kind == SKModNoticePublishFailed) {
            cell.detailTextLabel.text = L(@"Startup list update failed", @"起動時一覧を更新できませんでした");
        } else if ([self.startupList containsObject:name.lowercaseString]) {
            cell.detailTextLabel.text = L(@"In startup list", @"起動時一覧に登録済み");
        } else if ([row[@"state"] intValue] == SKYRIM_PLUGIN_LOAD) {
            cell.detailTextLabel.text = L(@"Absent from startup list", @"起動時一覧にありません");
        } else {
            cell.detailTextLabel.text = modStateText(row);
            if (row[@"requirements"]) cell.detailTextLabel.numberOfLines = 0;
        }
        return cell;
    }
    if (!self.choices.count) {
        cell.textLabel.text=L(@"No .esp / .esm files found", @".esp／.esmファイルはありません");
        cell.detailTextLabel.text=L(@"Use Add in the MOD screen, then restart the app.", @"MOD画面から追加した後、アプリを完全終了して開き直してください。");
        return cell;
    }
    NSDictionary *choice = self.choices[p.row];
    NSString *name = choice[@"name"];
    cell.textLabel.text = name;
    NSNumber *selected = choice[@"on"];
    if (!selected) {
        cell.detailTextLabel.text = L(@"Could not read this profile’s previous DLC choices.", @"このプロファイルの以前のDLC設定を読み取れませんでした。");
        return cell;
    }
    BOOL on = selected.boolValue;
    cell.detailTextLabel.text = on ? L(@"Turns on after restart", @"次回起動からオン")
                                   : L(@"Turns off after restart", @"次回起動からオフ");
    UISwitch *toggle = [UISwitch new];
    toggle.on = on;
    toggle.accessibilityLabel = name;
    [toggle addTarget:self action:@selector(toggled:) forControlEvents:UIControlEventValueChanged];
    cell.accessoryView = toggle;
    return cell;
}
- (void)toggled:(UISwitch *)toggle {
    NSString *name = toggle.accessibilityLabel;
    if (!name.length || !self.editor[@"available"][name.lowercaseString]) return;
    NSMutableArray<NSDictionary *> *rows = [self.editor[@"choices"] mutableCopy];
    NSUInteger existing = [rows indexOfObjectPassingTest:^BOOL(NSDictionary *row, NSUInteger index, BOOL *stop) {
        (void)index; (void)stop;
        return [row[@"name"] caseInsensitiveCompare:name] == NSOrderedSame;
    }];
    NSDictionary *value = @{@"name":name, @"on":@(toggle.on)};
    if (existing != NSNotFound) rows[existing] = value;
    else [rows addObject:value];
    [self persistChoices:rows];
    [self.tableView reloadData];
}
- (BOOL)tableView:(UITableView *)table canMoveRowAtIndexPath:(NSIndexPath *)p { return p.section == 0 && self.choices.count >= 2; }
- (UITableViewCellEditingStyle)tableView:(UITableView *)table editingStyleForRowAtIndexPath:(NSIndexPath *)p { return UITableViewCellEditingStyleNone; }
- (BOOL)tableView:(UITableView *)table shouldIndentWhileEditingRowAtIndexPath:(NSIndexPath *)p { return NO; }
- (NSIndexPath *)tableView:(UITableView *)table targetIndexPathForMoveFromRowAtIndexPath:(NSIndexPath *)from
      toProposedIndexPath:(NSIndexPath *)to {
    return to.section == 0 ? to : [NSIndexPath indexPathForRow:(NSInteger)self.choices.count - 1 inSection:0];
}
- (void)tableView:(UITableView *)table moveRowAtIndexPath:(NSIndexPath *)from toIndexPath:(NSIndexPath *)to {
    if (from.section || to.section || (NSUInteger)from.row >= self.choices.count ||
        (NSUInteger)to.row >= self.choices.count) return;
    NSDictionary *choice = self.choices[from.row];
    [self.choices removeObjectAtIndex:from.row];
    [self.choices insertObject:choice atIndex:to.row];
    NSMutableArray<NSDictionary *> *rows = [self.choices mutableCopy];
    NSDictionary *available = self.editor[@"available"];
    for (NSDictionary *saved in self.editor[@"choices"])
        if (!available[[saved[@"name"] lowercaseString]]) [rows addObject:saved];
    [self persistChoices:rows];
    dispatch_async(dispatch_get_main_queue(), ^{ [self.tableView reloadData]; });
}
@end


static SkyrimBenchmarkResult lastBenchmark;

static NSString *benchmarkTitle(unsigned scene) {
    switch (scene) {
    case SKYRIM_BENCH_TURN: return L(@"Turn in town", @"街で視点を振る");
    case SKYRIM_BENCH_MOVE: return L(@"Move outdoors", @"屋外を直進");
    case SKYRIM_BENCH_STILL: return L(@"Stand still without NPCs", @"NPCなしで待機");
    case SKYRIM_BENCH_MAGIC: return L(@"Magic without NPCs", @"NPCなしで魔法");
    case SKYRIM_BENCH_NPCS: return L(@"NPCs in combat", @"複数NPCの戦闘");
    case SKYRIM_BENCH_NPCS_MAGIC: return L(@"NPCs in combat with magic", @"複数NPCの戦闘と魔法");
    default: return L(@"Benchmark", @"ベンチマーク");
    }
}

static NSString *benchmarkInstruction(unsigned scene) {
    switch (scene) {
    case SKYRIM_BENCH_TURN:
        return L(@"Load a save facing the area you want to measure.", @"測りたい場所に視点を向けたセーブをロードします。");
    case SKYRIM_BENCH_MOVE:
        return L(@"Load a save facing a clear, straight stretch of road.", @"障害物のない直線の道に向いたセーブをロードします。");
    case SKYRIM_BENCH_STILL:
        return L(@"Load the same save you use for magic without NPCs.", @"「NPCなしで魔法」と同じセーブをロードします。");
    case SKYRIM_BENCH_NPCS:
        return L(@"Load the same combat save you use for NPCs with magic.", @"「複数NPCの戦闘と魔法」と同じセーブをロードします。");
    default:
        return L(@"Load a save facing the target with spells drawn in both hands and enough magicka for three casts.",
                 @"両手に魔法を構え、対象を正面にしたセーブをロードします。3回撃てる魔法とマジカを用意してください。");
    }
}

static NSString *benchmarkSummary(void) {
    const SkyrimBenchmarkResult *r = &lastBenchmark;
    if (r->status == SKYRIM_BENCH_INTERRUPTED) return L(@"Interrupted", @"中断");
    if (r->status == SKYRIM_BENCH_RESIZED) return L(@"Render size changed during the run", @"計測中に描画解像度が変わりました");
    if (r->status == SKYRIM_BENCH_INCOMPLETE) return L(@"Incomplete input or frame sample", @"入力またはフレームの計測が未完了");
    if (!r->status) return L(@"Run a scene to see its result.", @"シーンを実行すると結果が表示されます。");
    NSString *p99 = r->p99_ms == 2000 ? @"≥2000" : @(r->p99_ms).stringValue;
    return [NSString stringWithFormat:L(@"%.1f FPS · p99 %@ ms\nOver 100 ms: %u · longest %.1f ms",
                                              @"%.1f FPS · p99 %@ ms\n100ms超 %u回 · 最長 %.1fms"),
            r->total_ns ? r->intervals * 1e9 / r->total_ns : 0., p99, r->over100, r->max_ns / 1e6];
}

@interface SKBenchmark : UITableViewController
@end

static UIListContentConfiguration *settingsRowContent(UITableView *table, BOOL valueStyle) {
    BOOL sideBySide=valueStyle && !UIContentSizeCategoryIsAccessibilityCategory(table.traitCollection.preferredContentSizeCategory);
    UIListContentConfiguration *content=sideBySide ? UIListContentConfiguration.valueCellConfiguration : UIListContentConfiguration.subtitleCellConfiguration;
    content.prefersSideBySideTextAndSecondaryText=sideBySide;
    content.textProperties.font=[UIFont preferredFontForTextStyle:UIFontTextStyleBody compatibleWithTraitCollection:table.traitCollection];
    content.secondaryTextProperties.font=[UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline compatibleWithTraitCollection:table.traitCollection];
    content.textProperties.adjustsFontForContentSizeCategory=YES;
    content.secondaryTextProperties.adjustsFontForContentSizeCategory=YES;
    content.textProperties.numberOfLines=0;
    content.secondaryTextProperties.numberOfLines=0;
    content.textProperties.lineBreakMode=NSLineBreakByWordWrapping;
    content.secondaryTextProperties.lineBreakMode=NSLineBreakByWordWrapping;
    content.secondaryTextProperties.color=UIColor.secondaryLabelColor;
    content.textToSecondaryTextVerticalPadding=3;
    CGFloat vertical=MAX(10, ceil((44-content.textProperties.font.lineHeight)/2));
    content.directionalLayoutMargins=NSDirectionalEdgeInsetsMake(vertical,16,vertical,16);
    return content;
}

@implementation SKBenchmark
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = L(@"Benchmark", @"ベンチマーク");
    self.tableView.rowHeight = UITableViewAutomaticDimension;
    self.tableView.estimatedRowHeight = 60;
}
- (NSInteger)numberOfSectionsInTableView:(UITableView *)table { return 2; }
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    return section ? 1 : skyrim_mods_benchmark_profile_active() ? SKYRIM_BENCH_LAST : 1;
}
- (NSString *)tableView:(UITableView *)table titleForHeaderInSection:(NSInteger)section {
    return section ? L(@"Last run", @"直近の結果") : L(@"Choose a scene", @"シーンを選択");
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    if (section || skyrim_mods_benchmark_profile_active()) return nil;
    return L(@"Select the benchmark profile below. Before restarting, open Settings → MOD → Save Check and swipe a manual save to copy it into Benchmark. Restart and load the copy. Switch back in Settings → MOD → Profiles.",
             @"下の項目で専用プロファイルを選びます。再起動前に「設定 → MOD → セーブの確認」で手動セーブを横にスワイプして、ベンチマークにコピーします。再起動後はそのコピーをロードしてください。通常プレイに戻るときは「設定 → MOD → プロファイル」で切り替えます。");
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)p {
    UITableViewCell *cell=[table dequeueReusableCellWithIdentifier:@"benchmark-row"];
    if (!cell) cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"benchmark-row"];
    UIListContentConfiguration *content=settingsRowContent(table,NO);
    cell.selectionStyle=p.section ? UITableViewCellSelectionStyleNone : UITableViewCellSelectionStyleDefault;
    cell.accessoryType=p.section ? UITableViewCellAccessoryNone : UITableViewCellAccessoryDisclosureIndicator;
    if (p.section) {
        content.text = lastBenchmark.scene ? benchmarkTitle(lastBenchmark.scene) : L(@"Result", @"結果");
        NSMutableString *detail = [benchmarkSummary() mutableCopy];
        if (lastBenchmark.width && lastBenchmark.height)
            [detail appendFormat:L(@"\nRender size %u×%u", @"\n描画解像度 %u×%u"), lastBenchmark.width, lastBenchmark.height];
        content.secondaryText = detail;
    } else if (skyrim_mods_benchmark_profile_active()) {
        unsigned scene = (unsigned)p.row + 1;
        content.text = benchmarkTitle(scene);
        content.secondaryText = benchmarkInstruction(scene);
    } else {
        content.text = L(@"Select benchmark profile for restart", @"再起動用にベンチマークプロファイルを選ぶ");
    }
    cell.contentConfiguration=content;
    return cell;
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)p {
    [table deselectRowAtIndexPath:p animated:YES];
    if (p.section) return;
    if (!skyrim_mods_benchmark_profile_active()) {
        BOOL ok = skyrim_mods_select_benchmark_for_next_launch();
        UIAlertController *notice = [UIAlertController
            alertControllerWithTitle:ok ? L(@"Benchmark profile selected", @"ベンチマークプロファイルを選択しました") :
                L(@"Could not select the benchmark profile", @"ベンチマークプロファイルを選べませんでした")
            message:ok ? [self tableView:table titleForFooterInSection:0] : nil
            preferredStyle:UIAlertControllerStyleAlert];
        [notice addAction:[UIAlertAction actionWithTitle:L(@"OK", @"OK") style:UIAlertActionStyleDefault handler:nil]];
        [self presentViewController:notice animated:YES completion:nil];
        return;
    }
    unsigned scene = (unsigned)p.row + 1;
    NSString *message = [NSString stringWithFormat:@"%@\n\n%@", benchmarkInstruction(scene),
        L(@"The run lasts 20 seconds. Close the in-game menu within the five-second countdown. Disconnect controllers and tap the gear to stop the run.",
          @"20秒計測します。5秒のカウントダウン中にゲーム内メニューを閉じてください。コントローラーは外し、中断するときは歯車を押します。")];
    UIAlertController *confirm = [UIAlertController alertControllerWithTitle:benchmarkTitle(scene)
        message:message preferredStyle:UIAlertControllerStyleAlert];
    [confirm addAction:[UIAlertAction actionWithTitle:L(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [confirm addAction:[UIAlertAction actionWithTitle:L(@"Start", @"開始") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        [self.navigationController.presentingViewController dismissViewControllerAnimated:YES completion:^{
            if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive ||
                !skyrim_mods_benchmark_profile_active()) return;
            [overlay clearInput];
            NSProcessInfo *process = NSProcessInfo.processInfo;
            unsigned requested = renderTrial720 ? (unsigned)trialHeight : [startup[@"resolution"] unsignedIntValue];
            int customWidth, customHeight;
            if (!renderTrial720 && customRenderSize(startup, &customWidth, &customHeight)) requested = (unsigned)customHeight;
            if (skyrim_benchmark_start(scene, skyrim_mobile_now(), requested,
                                       skyrim_mobile_fps_limit(), (unsigned)process.thermalState,
                                       process.lowPowerModeEnabled))
                [overlay message:L(@"Benchmark starts in 5 seconds", @"ベンチマーク開始まで5秒")];
        }];
    }]];
    [self presentViewController:confirm animated:YES completion:nil];
}
@end

@implementation SKSettings
- (NSIndexPath *)actionAtPath:(NSIndexPath *)path {
    return self.sectionActions[path.section][path.row];
}
- (NSIndexPath *)visiblePathForAction:(NSIndexPath *)action {
    [self loadViewIfNeeded];
    for (NSUInteger section=0; section<self.sectionActions.count; ++section) {
        NSUInteger row=[self.sectionActions[section] indexOfObject:action];
        if (row!=NSNotFound) return [NSIndexPath indexPathForRow:row inSection:section];
    }
    return nil;
}
- (void)revealSettingsAction:(NSIndexPath *)action {
    self.actionToReveal=action;
}
- (void)refreshSettingsSections {
    self.sections=settingsSections(self.page);
    NSMutableArray *actions=[NSMutableArray arrayWithCapacity:self.sections.count];
    for (NSNumber *group in self.sections) [actions addObject:settingsActions(group.integerValue)];
    self.sectionActions=actions;
}
- (void)viewDidLoad {
    [super viewDidLoad]; [self refreshSettingsSections];
    self.tableView.estimatedRowHeight=56; self.tableView.rowHeight=UITableViewAutomaticDimension;
    self.navigationItem.rightBarButtonItem=[[UIBarButtonItem alloc] initWithTitle:L(@"Resume game", @"ゲームに戻る") style:UIBarButtonItemStyleDone target:self action:@selector(close)];
    self.navigationItem.rightBarButtonItem.accessibilityIdentifier=@"settings-done";
}
- (void)close { [overlay clearInput]; [self dismissViewControllerAnimated:YES completion:nil]; }
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    shaderSettingsPermission(YES);
    if (!self.actionToReveal) return;
    NSIndexPath *path=[self visiblePathForAction:self.actionToReveal];
    self.actionToReveal=nil;
    if (!path) return;
    [self.tableView scrollToRowAtIndexPath:path atScrollPosition:UITableViewScrollPositionMiddle animated:NO];
    [self.tableView layoutIfNeeded];
    UITableViewCell *cell=[self.tableView cellForRowAtIndexPath:path];
    [cell setHighlighted:YES animated:NO];
    [cell setHighlighted:NO animated:YES];
    UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, cell.accessoryView ?: cell);
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    self.title=settingsTitle(self.page);
    self.navigationItem.rightBarButtonItem.title=L(@"Resume game", @"ゲームに戻る");
    SKApplyMenuLanguage(self.navigationController);
    [self refreshSettingsSections];
    [self.tableView reloadData];
}
- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    shaderSettingsPermission(NO);
    ++self.shareRequest;
    self.preparingDiagnosticShare=NO;
}
- (NSInteger)numberOfSectionsInTableView:(UITableView *)table {
    return self.sections.count;
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    return self.sectionActions[section].count;
}
static NSString *settingsSectionTitle(NSInteger section) {
    switch (section) {
    case SKGroupPerformance: return L(@"Picture & performance", @"画質と動作");
    case SKGroupQuality: return L(@"Graphics quality", @"画質");
    case SKGroupMonitoring: return L(@"Frame rate & temperature", @"フレームレートと発熱");
    case SKGroupRenderSize: return L(@"Render size", @"描画サイズ");
    case SKGroupSurfaces: return L(@"Textures & filtering", @"テクスチャとフィルター");
    case SKGroupWorld: return L(@"Shadows & scenery", @"影と風景");
    case SKGroupGraphicsTrials: return L(@"Experimental options", @"試験機能");
    case SKGroupLayout: return L(@"Control layout", @"ボタン配置");
    case SKGroupMovement: return L(@"Camera & movement", @"視点と移動");
    case SKGroupControllers: return L(@"Controllers & menus", @"コントローラーとメニュー");
    case SKGroupAppLanguage: return L(@"App interface", @"アプリの表示");
    case SKGroupGameLanguage: return L(@"Game language", @"ゲームの言語");
    case SKGroupSaving: return L(@"Saving", @"セーブ");
    case SKGroupReports: return L(@"Diagnostic report", @"診断レポート");
    case SKGroupMeasurement: return L(@"Measurements", @"計測");
    case SKGroupRecording: return L(@"Recording", @"ログの記録");
    case SKGroupShaders: return L(@"Shader trials", @"シェーダーの比較");
    default: return nil;
    }
}
- (NSString *)tableView:(UITableView *)table titleForHeaderInSection:(NSInteger)section {
    return settingsSectionTitle(self.sections[section].integerValue);
}
static NSString *unevenCadenceNote(void) {
    const unsigned fps = (unsigned)value(@"fps", 0), hz = (unsigned)UIScreen.mainScreen.maximumFramesPerSecond;
    if (value(@"displaySync", 0) != 1 && fps != 45) return nil;
    if (!fps || skyrim_present_even_cadence(hz, fps)) return nil;
    return [NSString stringWithFormat:L(@"This screen refreshes at %u Hz, so a %u FPS limit cannot be shown evenly; some frames stay on screen longer. A limit that divides the refresh rate (for example 30 or 60) stays even.",
        @"この画面の更新は%uHzのため、%uFPS上限では均等にならず、一部のフレームが長く表示されます。更新率で割り切れる上限（30や60など）なら均等になります。"), hz, fps];
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    section=self.sections[section].integerValue;
    switch (section) {
    case SKGroupPerformance: {
        NSString *base=L(@"The FPS limit changes immediately. To apply resolution or Lightweight mode, save your game, fully close the app and reopen it.",
                         @"FPS上限はすぐに変わります。解像度と軽量モードは、ゲーム内で保存してアプリを完全終了し、開き直すと反映されます。");
        if (renderRecovery) return [base stringByAppendingFormat:@"\n%@",
            L(@"The last high-resolution attempt did not confirm a frame. Choose a render height to try again.",
              @"前回の高解像度設定で描画を確認できませんでした。再試行するには、描画の高さを選び直してください。")];
        return base;
    }
    case SKGroupQuality:
        return L(@"Presets change several settings at once. At the next launch, Lightweight mode can limit the result while preserving your choices.",
                 @"プリセットでは複数の項目をまとめて変更します。次回起動時に軽量モードが有効なら、選んだ設定を保ったまま画質に上限がかかります。");
    case SKGroupMonitoring: {
        NSString *base=L(@"A lower FPS limit reduces heat. Thermal protection can lower it to 30 or 24 FPS when your iPhone gets hot.",
                         @"FPS上限を下げると発熱を抑えられます。高温時の自動抑制をオンにすると、iPhoneが熱くなったときに上限が30または24FPSに下がります。");
        NSString *note=unevenCadenceNote();
        return note ? [base stringByAppendingFormat:@"\n%@",note] : base;
    }
    case SKGroupSurfaces:
        return L(@"Save your game, fully close the app and reopen it to apply graphics changes. Keep current leaves the game's existing value in place.",
                 @"画質の変更は、ゲーム内で保存してアプリを完全終了し、開き直すと反映されます。「維持」を選ぶとゲームの現在値をそのまま使います。");
    case SKGroupGraphicsTrials:
        return L(@"Back up your saves before loading fewer cells. Distant events may stop running, and returning to the original range can misplace objects in those saves.",
                 @"読み込む範囲を狭める前に、セーブをバックアップしてください。遠くのイベントが進まなくなったり、範囲を元に戻したときに、その間に作ったセーブで物の位置がずれたりすることがあります。");
    case SKGroupLayout:
        return L(@"Edit layout closes settings. Drag the buttons into place, then tap the checkmark to save.", @"「配置を編集」で設定が閉じます。ボタンをドラッグし、チェックマークで位置を保存してください。");
    case SKGroupMovement:
        return L(@"Drag outside the buttons to look around. These settings apply when you resume the game.",
                 @"ボタンのない場所をドラッグすると視点を動かせます。ここでの変更はゲームに戻ると反映されます。");
    case SKGroupControllers:
        return touchSettingRows>6 ? L(@"With Menu layout switch on, tap the gamepad icon in a menu to switch between the usual and compact layouts.",
                                      @"メニューのボタン配置切替をオンにすると、メニュー内のゲームパッドアイコンで通常配置とコンパクト配置を切り替えられます。") : nil;
    case SKGroupAppLanguage:
        return L(@"The app language changes immediately.", @"アプリの表示言語はすぐに変わります。");
    case SKGroupSaving:
        return L(@"Changes apply after a full app restart. With autosave off, save manually when pausing, travelling, waiting or resting. Keep current preserves the game's autosave settings.",
                 @"アプリを完全終了して開き直すと反映されます。オフではメニューを開くときや移動・待機・休息の際に手動で保存してください。「維持」ではゲームの現在の設定を使います。");
    case SKGroupGameLanguage: {
        NSString *description = L(@"Save your game, fully close the app and reopen it to change game text or voices. English is used when the selected language pack is unavailable.",
            @"テキストと音声は、ゲーム内で保存してアプリを完全終了し、開き直すと変わります。選んだ言語のパックが使えない場合は英語になります。");
        if (skyrim_mods_has_arabic_text())
            description = [description stringByAppendingFormat:@"\n%@", L(
                @"Arabic text (العربية) is available from the enabled translation MOD.",
                @"アラビア語MODが有効なので、ゲームのテキストで「العربية」を選べます。")];
        NSString *fallback = gameLanguageFallback();
        return fallback ? [description stringByAppendingFormat:@"\n%@", fallback] : description;
    }
    case SKGroupReports:
        return L(@"The report contains performance, settings and error codes from this session and the previous one when available. Game files and saves are excluded.",
                 @"今回のプレイと、記録があれば前回のプレイの性能・設定・エラー番号をまとめます。ゲームファイルやセーブデータは含まれません。");
    case SKGroupRecording:
        return L(@"Enable the recording you need, save your game and restart the app. Reproduce the problem, then share the report.",
                 @"必要な記録をオンにしてゲーム内で保存し、アプリを再起動してください。問題が起きる操作をもう一度行ってから、レポートを共有します。");
    case SKGroupShaders:
        return L(@"For comparisons, change one option at a time, save in the game and restart the app. Preparation can affect startup time and temperature. The game pauses in Settings. Incompatible caches are rebuilt.", @"比較するときは1項目ずつ変更し、ゲーム内で保存してからアプリを再起動してください。準備処理は起動時間と発熱に影響することがあります。設定を開くとゲームは一時停止します。互換性のないキャッシュは作り直します。");
    default: return nil;
    }
}
- (NSDictionary *)row:(NSIndexPath *)p {
    if (p.section==6) return shaderRows()[p.row];
    if (p.section==0) return @[
       @{@"key":@"fps",@"title":L(@"FPS limit", @"FPS上限"),@"values":fpsChoices(),@"labels":@[L(@"No additional limit", @"追加制限なし"),@"24",@"30",@"40",@"45",@"60"]},
       @{@"key":@"thermal",@"title":L(@"Thermal protection", @"高温時の自動抑制"),@"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")]},
       @{@"key":@"hud",@"title":L(@"Show FPS & thermal state", @"FPS・発熱状態の表示"),@"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")],@"default":@1},
       @{@"key":@"verbose",@"title":L(@"Detailed diagnostics", @"詳細診断ログ"),@"values":@[@0,@1],@"labels":@[L(@"Off (normal)", @"オフ（通常）"),L(@"On (diagnostics)", @"オン（調査用）")]}
    ][p.row];
    if (p.section==1) return @[
       @{@"key":@"sensitivity",@"title":L(@"Look sensitivity", @"視点感度"),@"values":@[@.25,@.5,@.75,@1,@1.5,@2,@3,@4],@"default":@1.5},
       @{@"key":@"invert",@"title":L(@"Invert vertical look", @"視点の上下反転"),@"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")]},
       @{@"key":@"deadzone",@"title":L(@"Movement deadzone", @"移動スティックの遊び"),@"values":@[@0,@.05,@.10,@.15,@.2,@.3],@"default":@.1},
       @{@"key":@"size",@"title":L(@"Control size", @"ボタンの大きさ"),@"values":@[@.8,@1,@1.2,@1.4],@"default":@1},
       @{@"key":@"opacity",@"title":L(@"Control opacity", @"ボタンの不透明度"),@"values":@[@.25,@.4,@.6,@.8,@1],@"default":@.8},
       @{@"key":@"hideTouchWithController",@"title":L(@"Hide touch controls with a controller", @"コントローラー接続時にタッチ操作を隠す"),
         @"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")],@"default":@1},
       @{@"key":@"menuTouch",@"title":L(@"Menu layout switch", @"メニューのボタン配置切替"),@"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")],@"default":@1},
       @{@"key":@"menuFocus",@"title":L(@"Tap to highlight an item or spell (trial, after restart)",
                                      @"持ち物・魔法をタップで選択（試験機能・次回起動）"),
         @"values":@[@0,@1],@"labels":@[L(@"Off", @"オフ"),L(@"On", @"オン")],@"default":@0}
    ][p.row];
    if (p.section==4) return @{@"key":@"autosave",@"title":L(@"Autosave", @"オートセーブ"),@"values":@[@-1,@0,@1],@"labels":@[L(@"Keep current", @"現在の設定を維持"),L(@"Off", @"オフ"),L(@"On", @"オン")],@"default":@-1};
    if (p.section==5 && p.row==1) {
        BOOL arabic = skyrim_mods_has_arabic_text();
        return @{@"key":@"game_text",@"title":L(@"Game text — after restart", @"ゲームのテキスト — 次回起動"),
                 @"values":arabic ? @[@0,@1,@(SKYRIM_GAME_ARABIC)] : @[@0,@1],
                 @"labels":arabic ? @[@"English",@"日本語",@"العربية"] : @[@"English",@"日本語"]};
    }
    if (p.section==5 && p.row==0)
        return @{@"key":@"language",@"title":L(@"App language", @"アプリの言語"),
                 @"values":SKUILanguageChoices(),@"labels":SKUILanguageNames()};
    if (p.section==5 && p.row==2)
        return @{@"key":@"game_voices",@"title":L(@"Game voices — after restart", @"ゲームの音声 — 次回起動"),@"values":@[@0,@1],@"labels":@[@"English",@"日本語"]};
    if (p.section==2 && p.row > 0 && p.row <= (NSInteger)graphicsRows().count) return graphicsRows()[p.row-1];
    if (p.section==2 && (NSUInteger)p.row == graphicsRows().count+1) return lightweightRow();
    if (p.section==2 && (NSUInteger)p.row == graphicsRows().count+2) return gridsRow();
#ifdef SKYRIM_IOS_ENB
    if (p.section==2 && (NSUInteger)p.row == graphicsRows().count+6)
        return @{@"key":@"displayGrade", @"title":L(@"Display colors", @"画面の色調"), @"default":@0,
                 @"values":@[@0,@1], @"labels":@[L(@"Original", @"元の色"), L(@"Warm tones", @"暖色")]};
#endif
    return nil;
}

static NSNumber *settingDefault(NSDictionary *option, NSIndexPath *action) {
    return option[@"default"] ?: (action.section==2 ? [option[@"values"] firstObject] : @0);
}
static BOOL liveSwitchAction(NSIndexPath *action) {
    if (action.section==0) return action.row==1 || action.row==2;
    return action.section==1 && (action.row==1 || action.row==5 || action.row==6);
}
static BOOL requiresRestart(NSIndexPath *action) {
    return action.section==2 || action.section==4 || action.section==6 ||
        (action.section==0 && action.row==3) || (action.section==1 && action.row==7) ||
        (action.section==5 && action.row!=0);
}
static NSString *settingValueSummary(NSDictionary *option, NSIndexPath *action) {
    NSString *key=option[@"key"];
    NSNumber *fallback=settingDefault(option,action);
    NSNumber *selected=settings[key] ?: fallback;
    BOOL pending=requiresRestart(action) && ![selected isEqualToNumber:(startup[key] ?: fallback)];
    NSString *summary=choiceLabel(option,selected);
    if ([key isEqualToString:@"game_text"] && selected.unsignedIntValue==SKYRIM_GAME_ARABIC &&
        ![option[@"values"] containsObject:selected]) summary=L(@"Arabic MOD unavailable", @"アラビア語MODなし");
    if ([key isEqualToString:@"resolution"]) {
        int width=0, height=0, startupWidth=0, startupHeight=0;
        BOOL custom=customRenderSize(settings,&width,&height);
        BOOL startupCustom=customRenderSize(startup,&startupWidth,&startupHeight);
        if (custom) summary=[NSString stringWithFormat:@"%d × %d",width,height];
        pending=pending || custom!=startupCustom || width!=startupWidth || height!=startupHeight;
    }
    return pending ? [NSString stringWithFormat:L(@"%@ · Restart to apply", @"%@・再起動で反映"),summary] : summary;
}
- (void)setLivePreference:(NSString *)key enabled:(BOOL)enabled {
    settings[key]=@(enabled);
    persist();
    [overlay refreshLanguage];
    [overlay setNeedsLayout];
}

- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)p {
    p=[self actionAtPath:p];
    NSDictionary *option=[self row:p];
    BOOL hasSwitch=liveSwitchAction(p);
    NSString *reuse=hasSwitch ? @"settings-toggle" : @"settings-detail";
    UITableViewCell *cell=[table dequeueReusableCellWithIdentifier:reuse];
    if (!cell) cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:reuse];
    UIListContentConfiguration *content=settingsRowContent(table,option!=nil || p.section==2);
    content.text=option[@"title"] ?: settingsActionTitle(p);
    cell.accessoryView=nil;
    cell.accessoryType=UITableViewCellAccessoryDisclosureIndicator;
    cell.selectionStyle=UITableViewCellSelectionStyleDefault;
    cell.accessibilityTraits=UIAccessibilityTraitButton;
    NSString *symbol=nil;
    if (option) {
        NSString *key=option[@"key"];
        cell.accessibilityIdentifier=[@"settings-option-" stringByAppendingString:key];
        if (hasSwitch) {
            UISwitch *control=[UISwitch new];
            control.on=[(settings[key] ?: settingDefault(option,p)) boolValue];
            control.accessibilityLabel=content.text;
            control.accessibilityLanguage=SKUILanguageCode(SKCurrentUILanguage());
            control.accessibilityIdentifier=[@"settings-switch-" stringByAppendingString:key];
            __weak SKSettings *weakSettings=self;
            [control addAction:[UIAction actionWithHandler:^(__kindof UIAction *action) {
                UISwitch *sender=action.sender;
                [weakSettings setLivePreference:key enabled:sender.on];
            }] forControlEvents:UIControlEventValueChanged];
            cell.accessoryType=UITableViewCellAccessoryNone;
            cell.accessoryView=control;
            cell.isAccessibilityElement=NO;
            cell.accessibilityElements=@[control];
        } else {
            content.secondaryText=settingValueSummary(option,p);
        }
    } else if (p.section==10) {
        BOOL graphics=p.row==SKSettingsAdvancedGraphics;
        cell.accessibilityIdentifier=graphics ? @"settings-advanced-graphics" : @"settings-advanced-diagnostics";
        symbol=graphics ? @"slider.horizontal.3" : @"wrench.and.screwdriver";
        content.secondaryText=graphics ? L(@"Textures, shadows and rendering trials", @"テクスチャ・影・描画の試験機能")
            : L(@"Recording and shader trials", @"ログの記録とシェーダーの比較");
    } else if (p.section==7 && p.row!=1) {
        BOOL share=p.row==2;
        cell.accessibilityIdentifier=share ? @"settings-share-report" : @"settings-send-report";
        symbol=share ? @"square.and.arrow.up" : @"desktopcomputer";
        cell.accessoryType=UITableViewCellAccessoryNone;
        if (share)
            content.secondaryText=self.preparingDiagnosticShare ? L(@"Preparing diagnostics…", @"診断ログを準備しています…") :
                self.shareDiagnosticResult ?: L(@"Save to Files or choose an app.", @"「ファイル」に保存するか、共有先のアプリを選べます。");
        else
            content.secondaryText=self.sendingDiagnostics ? L(@"Sending…", @"送信中…") : self.sendDiagnosticResult ?:
                (skyrim_diagnostics_available() ? L(@"Keep your PC awake and connected to Tailscale.", @"PCを起動したまま、Tailscaleに接続してください。") : L(@"Not paired", @"未接続"));
        if (self.sendingDiagnostics || self.preparingDiagnosticShare) {
            cell.accessibilityTraits|=UIAccessibilityTraitNotEnabled;
            cell.selectionStyle=UITableViewCellSelectionStyleNone;
            if ((share && self.preparingDiagnosticShare) || (!share && self.sendingDiagnostics)) {
                UIActivityIndicatorView *spinner=[[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
                [spinner startAnimating];
                cell.accessoryView=spinner;
            }
        }
    } else if (p.section==9 || p.section==7) {
        BOOL benchmark=p.section==9;
        cell.accessibilityIdentifier=benchmark ? @"settings-run-benchmark" : @"settings-water-probe";
        symbol=benchmark ? @"speedometer" : @"drop";
    } else if (p.section==3) {
        cell.accessibilityIdentifier=p.row ? @"settings-reset-layout" : @"settings-edit-layout";
        cell.accessoryType=UITableViewCellAccessoryNone;
        content.textProperties.color=p.row ? UIColor.systemRedColor : cell.tintColor;
        if (!p.row) symbol=@"hand.draw";
    } else if (p.row==0) {
        cell.accessibilityIdentifier=@"settings-graphics-preset";
    } else {
        NSInteger n=graphicsRows().count;
        if (p.row==n+4) {
            unsigned width=0, height=0;
            skyrim_benchmark_get_render_size(&width,&height);
            cell.accessibilityIdentifier=@"settings-render-size";
            content.secondaryText=width && height ? [NSString stringWithFormat:@"%u×%u",width,height] : @"—";
            cell.accessoryType=UITableViewCellAccessoryNone;
            cell.selectionStyle=UITableViewCellSelectionStyleNone;
            cell.accessibilityTraits=UIAccessibilityTraitStaticText;
        } else if (p.row==n+5) {
            cell.accessibilityIdentifier=@"settings-custom-resolution";
        } else {
            cell.accessibilityIdentifier=@"settings-render-trial";
            cell.accessoryType=UITableViewCellAccessoryNone;
            content.textProperties.color=cell.tintColor;
            if ([NSFileManager.defaultManager fileExistsAtPath:renderTrialRequestPath()])
                content.secondaryText=L(@"Scheduled", @"予約済み");
        }
    }
    if (symbol) content.image=[UIImage systemImageNamed:symbol];
    cell.contentConfiguration=content;
    return cell;
}
- (void)applyPreset:(NSUInteger)p {
    /* Each tuple uses only existing SkyrimPrefs keys; no shader or game-code patch. */
    const double v[5][11]={{360,2,1,0,0,512,1500,0,2.5,0,0},
        {540,1,2,1,0,1024,2000,1000,5,0,1},{720,0,4,1,0,1024,3000,3000,8,1,1},
        {900,0,8,1,2,2048,6000,6000,12,1,1},{2160,0,16,0,4,4096,8000,9000,15,1,1}};
    NSArray *rows=graphicsRows();
    for (NSUInteger i=0;i<rows.count;++i) settings[rows[i][@"key"]]=@(v[p][i]);
    clearCustomRenderSize();
    [NSFileManager.defaultManager removeItemAtPath:renderAttemptPath() error:NULL];
    persist(); [self.tableView reloadData]; [overlay message:L(@"Graphics saved. Applies after restart.", @"画質を保存しました。次回起動から反映します")];
}

static int customDimensionText(NSString *text) {
    if (!text.length || text.length > 4) return 0;
    unichar digits[4];
    [text getCharacters:digits range:NSMakeRange(0, text.length)];
    return skyrim_mobile_parse_render_dimension(digits, (unsigned)text.length);
}

- (void)editCustomResolution {
    int width = 0, height = 0;
    const BOOL custom = customRenderSize(settings, &width, &height);
    UIAlertController *dialog = [UIAlertController alertControllerWithTitle:L(@"Custom resolution", @"解像度を入力")
        message:L(@"Enter a landscape size in pixels. The screen and Lightweight mode may limit the actual size.",
                  @"横長のサイズをピクセル単位で入力してください。実際のサイズには画面と軽量モードの上限が適用されます。")
        preferredStyle:UIAlertControllerStyleAlert];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.placeholder = L(@"Width (e.g. 2560)", @"幅（例 2560）");
        field.accessibilityIdentifier = @"custom-render-width";
        field.keyboardType = UIKeyboardTypeASCIICapableNumberPad;
        if (custom) field.text = [NSString stringWithFormat:@"%d", width];
    }];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.placeholder = L(@"Height (e.g. 1440)", @"高さ（例 1440）");
        field.accessibilityIdentifier = @"custom-render-height";
        field.keyboardType = UIKeyboardTypeASCIICapableNumberPad;
        if (custom) field.text = [NSString stringWithFormat:@"%d", height];
    }];
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    __weak UIAlertController *weakDialog = dialog;
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Apply", @"適用") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        NSArray<UITextField *> *fields = weakDialog.textFields;
        const int inputWidth = customDimensionText(fields.firstObject.text);
        const int inputHeight = customDimensionText(fields.lastObject.text);
        if (!skyrim_mobile_valid_custom_size(inputWidth, inputHeight)) {
            [overlay message:L(@"Enter a width from 320 to 8192 and a height from 240 up to the width.",
                               @"幅は320〜8192、高さは240以上で幅以下の整数を入力してください。")];
            return;
        }
        [settings removeObjectForKey:@"resolution"];
        settings[@"customRenderWidth"] = @(inputWidth);
        settings[@"customRenderHeight"] = @(inputHeight);
        [NSFileManager.defaultManager removeItemAtPath:renderAttemptPath() error:NULL];
        persist();
        [self.tableView reloadData];
        [overlay message:L(@"Graphics saved. Applies after restart.", @"画質を保存しました。次回起動から反映します")];
    }]];
    [self presentViewController:dialog animated:YES completion:nil];
}
- (BOOL)canPresentDiagnosticResult {
    return self.viewIfLoaded.window && self.navigationController.topViewController==self &&
        !self.isMovingFromParentViewController && !self.isBeingDismissed && !self.navigationController.isBeingDismissed &&
        !self.presentedViewController && UIApplication.sharedApplication.applicationState==UIApplicationStateActive;
}
- (void)shareDiagnosticReportFromRow:(NSIndexPath *)row {
    if (self.sendingDiagnostics || self.preparingDiagnosticShare || self.presentedViewController) return;
    NSUInteger request=++self.shareRequest;
    self.preparingDiagnosticShare=YES;
    self.shareDiagnosticResult=nil;
    [self.tableView reloadData];
    logDiagnosticSettings();
    skyrim_light_log_summary();
    __weak SKSettings *weakSettings=self;
    skyrim_diagnostics_prepare_share(^(NSItemProvider *item) {
        SKSettings *controller=weakSettings;
        if (!controller || request!=controller.shareRequest) return;
        controller.preparingDiagnosticShare=NO;
        if (!item) {
            controller.shareDiagnosticResult=L(@"Could not prepare the report. The original logs are still on this iPhone.",
                                               @"診断ログを準備できませんでした。元のログはiPhoneに残っています。");
        }
        [controller.tableView reloadData];
        if (![controller canPresentDiagnosticResult]) return;
        if (!item) { UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification,controller.shareDiagnosticResult); return; }
        UIActivityItemsConfiguration *items=[[UIActivityItemsConfiguration alloc] initWithItemProviders:@[item]];
        UIActivityViewController *share=[[UIActivityViewController alloc] initWithActivityItemsConfiguration:items];
        UIView *source=[controller.tableView cellForRowAtIndexPath:row] ?: controller.view;
        share.popoverPresentationController.sourceView=source;
        share.popoverPresentationController.sourceRect=source.bounds;
        [controller presentViewController:share animated:YES completion:nil];
    });
}
- (void)chooseWaterProbe {
    UIAlertController *confirm = [UIAlertController
        alertControllerWithTitle:L(@"Sample water rendering", @"水中描画を計測")
        message:L(@"Face the same nearby rock from above and below the surface. Run one sample from each position.",
                  @"同じ近くの岩を、水面の上と下から見て、それぞれ1回ずつ計測してください。")
        preferredStyle:UIAlertControllerStyleAlert];
    NSArray<NSString *> *positions = @[L(@"Above water", @"水面の上"), L(@"Underwater", @"水面の下")];
    for (NSUInteger index = 0; index < positions.count; ++index) {
        unsigned scene = index == 0 ? SKYRIM_WATER_PROBE_SURFACE : SKYRIM_WATER_PROBE_SUBMERGED;
        [confirm addAction:[UIAlertAction actionWithTitle:positions[index] style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
            UIViewController *presenter = self.navigationController.presentingViewController;
            [presenter dismissViewControllerAnimated:YES completion:^{
                if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;
                [overlay clearInput];
                skyrim_water_probe_request(scene);
                [overlay message:L(@"Sampling starts in 4 seconds. Close the game menu and hold the view.",
                                   @"4秒後に計測します。ゲーム内のメニューを閉じて、視点をそのままにしてください。")];
            }];
        }]];
    }
    [confirm addAction:[UIAlertAction actionWithTitle:L(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:confirm animated:YES completion:nil];
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)p {
    [table deselectRowAtIndexPath:p animated:YES];
    NSIndexPath *visiblePath=p;
    p=[self actionAtPath:p];
    if (p.section==10) {
        SKSettings *child=[[SKSettings alloc] initWithStyle:UITableViewStyleInsetGrouped];
        child.page=(SKSettingsPage)p.row;
        [self.navigationController pushViewController:child animated:YES];
        return;
    }
    if (liveSwitchAction(p)) {
        NSDictionary *option=[self row:p];
        NSString *key=option[@"key"];
        BOOL enabled=![(settings[key] ?: settingDefault(option,p)) boolValue];
        [self setLivePreference:key enabled:enabled];
        UISwitch *control=(UISwitch *)[table cellForRowAtIndexPath:visiblePath].accessoryView;
        [control setOn:enabled animated:YES];
        return;
    }
    if (p.section==9) {
        [self.navigationController pushViewController:[[SKBenchmark alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
        return;
    }
    if (p.section==7 && p.row == 1) {
        [self chooseWaterProbe];
        return;
    }
    if (p.section==7 && p.row == 2) {
        [self shareDiagnosticReportFromRow:visiblePath];
        return;
    }
    if (p.section==7) {
        if (self.sendingDiagnostics || self.preparingDiagnosticShare) return;
        self.sendingDiagnostics=YES;
        self.sendDiagnosticResult=nil;
        [table reloadData];
        logDiagnosticSettings();
        skyrim_light_log_summary();
        __weak SKSettings *weakSettings=self;
        skyrim_diagnostics_send(^(SkyrimDiagnosticStatus status, NSString *receipt) {
            SKSettings *controller=weakSettings;
            if (!controller) return;
            NSString *message;
            switch (status) {
            case SkyrimDiagnosticSent:
                message=[NSString stringWithFormat:L(@"Received by PC (%@). Let us know in the chat.", @"PCで受信しました（%@）。チャットで知らせてください。"), [receipt substringToIndex:MIN((NSUInteger)8,receipt.length)]]; break;
            case SkyrimDiagnosticNotConfigured:
                message=L(@"No PC is paired. Use Share diagnostic report to send the file.", @"送信先のPCは登録されていません。「診断ファイルを共有」からファイルを送れます。"); break;
            case SkyrimDiagnosticBusy:
                message=L(@"Diagnostics are already being sent.", @"診断ログを送信中です。"); break;
            case SkyrimDiagnosticCaptureFailed:
                message=L(@"Could not prepare the report. The original logs are still on this iPhone.", @"診断ログを準備できませんでした。元のログはiPhoneに残っています。"); break;
            case SkyrimDiagnosticConnectionFailed:
                message=L(@"Could not confirm receipt. Check the PC and Tailscale, then tap again to retry the same report.", @"受信を確認できませんでした。PCとTailscaleの接続を確認し、もう一度押すと同じログを再送します。"); break;
            default:
                message=L(@"The PC did not confirm this report. Tell us in the chat; the logs are still on this iPhone.", @"PCから正しい受信確認が届きませんでした。ログはiPhoneに残っています。チャットで知らせてください。"); break;
            }
            controller.sendingDiagnostics=NO;
            controller.sendDiagnosticResult=message;
            [controller.tableView reloadData];
            if ([controller canPresentDiagnosticResult]) UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification,message);
        });
        return;
    }
    if (p.section==3 && !p.row) {
        [self dismissViewControllerAnimated:YES completion:^{[overlay beginLayout];}]; return;
    }
    if (p.section==2 && p.row == (NSInteger)graphicsRows().count+5) {
        [self editCustomResolution];
        return;
    }
    if (p.section==2 && p.row == (NSInteger)graphicsRows().count+4) return;
    if (p.section==2 && p.row == (NSInteger)graphicsRows().count+3) {
        skyrim_ios_stage("render-trial-tapped");
        NSFileManager *files = NSFileManager.defaultManager;
        NSString *path = renderTrialRequestPath();
        BOOL scheduled = [files fileExistsAtPath:path];
        BOOL changed = scheduled ? [files removeItemAtPath:path error:NULL] :
            [[NSData data] writeToFile:path options:NSDataWritingAtomic error:NULL];
        skyrim_ios_stage(!changed ? "render-trial-write-failed" :
                         scheduled ? "render-trial-cancelled" : "render-trial-booked");
        [table reloadData];
        [overlay message:!changed ? L(@"Could not change the 720p trial.", @"720p試験の予約を変更できませんでした") :
            scheduled ? L(@"720p trial cancelled.", @"720p試験の予約を取り消しました") :
            L(@"Save your game and fully close the app. 720p applies to the next launch.", @"ゲーム内で保存してアプリを完全終了してください。次の起動だけ720pになります")];
        return;
    }
    NSDictionary *option=[self row:p];
    NSString *explanation=nil;
    if ([option[@"key"] isEqualToString:@"grids"])
        explanation=[self tableView:table titleForFooterInSection:visiblePath.section];
    else if (option) {
        NSString *choice=settingValueSummary(option,p);
        explanation=[NSString stringWithFormat:L(@"Current selection · %@", @"現在の設定・%@"),choice];
    } else if (p.section==3)
        explanation=L(@"This restores the original button positions.", @"ボタンが最初の位置に戻ります。");
    else if (p.section==2)
        explanation=L(@"A preset replaces the saved resolution and quality settings. Ultra can lower the frame rate.", @"プリセットで保存済みの解像度と画質をまとめて変更します。最高画質ではフレームレートが下がることがあります。");
    NSString *title=p.section==3 ? L(@"Reset control layout?", @"ボタン配置を戻しますか？") : option[@"title"] ?: settingsActionTitle(p);
    UIAlertController *sheet=[UIAlertController alertControllerWithTitle:title message:explanation preferredStyle:UIAlertControllerStyleActionSheet];
    if (p.section==3) {
        [sheet addAction:[UIAlertAction actionWithTitle:L(@"Reset layout", @"配置をリセット") style:UIAlertActionStyleDestructive handler:^(UIAlertAction *action){
            [overlay.positions removeAllObjects]; [NSUserDefaults.standardUserDefaults removeObjectForKey:@"mobile-layout-v1"]; [overlay setNeedsLayout];
        }]];
    } else if (p.section==2 && !p.row) {
        for (NSUInteger i=0;i<presets().count;++i) [sheet addAction:[UIAlertAction actionWithTitle:presets()[i] style:UIAlertActionStyleDefault handler:^(UIAlertAction *action){[self applyPreset:i];}]];
    } else {
        NSDictionary *row=option;
        const BOOL resolution = [row[@"key"] isEqualToString:@"resolution"];
        for (NSNumber *choice in row[@"values"]) [sheet addAction:[UIAlertAction actionWithTitle:choiceLabel(row,choice) style:UIAlertActionStyleDefault handler:^(UIAlertAction *action){
            settings[row[@"key"]]=choice;
            if (resolution) clearCustomRenderSize();
            persist(); [overlay refreshLanguage]; [overlay setNeedsLayout];
            if (p.section == 5 && p.row == 0) {
                SKRefreshUILanguage();
                SKApplyMenuLanguage(self.navigationController);
                self.navigationController.viewControllers.firstObject.title=settingsTitle(SKSettingsHome);
                for (UIViewController *screen in self.navigationController.viewControllers) {
                    if ([screen isKindOfClass:SKSettings.class]) {
                        SKSettings *settingsPage=(SKSettings *)screen;
                        settingsPage.title=settingsTitle(settingsPage.page);
                        settingsPage.navigationItem.rightBarButtonItem.title=L(@"Resume game", @"ゲームに戻る");
                    }
                }
            }
            if (resolution)
                [NSFileManager.defaultManager removeItemAtPath:renderAttemptPath() error:NULL];
            if ([row[@"key"] isEqualToString:@"autosave"])
                [overlay message:L(@"Autosave setting saved. Applies after restart.", @"自動保存の設定を保存しました。次回起動から反映します")];
            if ([row[@"key"] isEqualToString:@"lightweight"])
                [overlay message:L(@"Lightweight mode saved. Applies after restart.", @"軽量モードを保存しました。次回起動から反映します")];
            if ([row[@"key"] isEqualToString:@"displayGrade"])
                [overlay message:L(@"Saved. Applies after restart.", @"保存しました。次回起動から反映します")];
            if ([row[@"key"] isEqualToString:@"grids"])
                [overlay message:choice.intValue ? L(@"Saved. Applies after restart. Back up your saves first: far-away events may not run, and going back to Off can misplace things in a save made with fewer cells.",
                                                     @"保存しました。次回起動から反映します。先にセーブのバックアップを作ってください。遠くの出来事が動かないことがあり、狭いまま作ったセーブをオフに戻すと物の位置がずれることがあります。")
                                                 : L(@"Saved. Applies after restart.", @"保存しました。次回起動から反映します")];
            if (p.section==6 && p.row>=SKYRIM_SHADER_CPU_SAMPLE)
                [overlay message:L(@"Saved. Applies after restart.", @"保存しました。次回起動から反映します")];
            else if (p.section==6)
                [overlay message:L(@"Shader option saved. Applies after restart.", @"シェーダー設定を保存しました。次回起動から反映します")];
            if (p.section==5 && p.row) {
                unsigned status = p.row == 1 ? gameLanguagePacks.text_status : gameLanguagePacks.voices_status;
                [overlay message:choice.unsignedIntValue == SKYRIM_GAME_JAPANESE && status != SKYRIM_GAME_PACK_READY ?
                    L(@"Japanese is not ready for this option. English will be used until a supported pack is installed; restart after installation.",
                      @"この項目の日本語パックは未導入・未対応のため英語になります。対応パック導入後に再起動してください。") :
                    L(@"Game language saved. Fully close and reopen the app to apply.", @"ゲームの言語を保存しました。アプリを完全終了して開き直すと反映します。")];
            }
            [table reloadData];
        }]];
    }
    [sheet addAction:[UIAlertAction actionWithTitle:L(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    UIView *source=[table cellForRowAtIndexPath:visiblePath] ?: table;
    sheet.popoverPresentationController.sourceView=source;
    sheet.popoverPresentationController.sourceRect=source.bounds;
    [self presentViewController:sheet animated:YES completion:nil];
}
@end

static SKSettingsLink *settingsLink(SKSettingsPage page, NSString *key, NSString *title,
                                    NSString *subtitle, NSString *symbol) {
    SKSettingsLink *link=[SKSettingsLink new];
    link.page=page; link.key=key; link.title=title; link.subtitle=subtitle; link.symbol=symbol;
    return link;
}

NSArray<SKSettingsLink *> *SKSettingsCategories(void) {
    return @[
        settingsLink(SKSettingsMods, @"mods", settingsTitle(SKSettingsMods),
            modNoticeText() ?: L(@"Files, profiles and plugin order", @"ファイルの追加・プロファイル・読み込み順"), @"shippingbox"),
        settingsLink(SKSettingsDisplay, @"display", settingsTitle(SKSettingsDisplay),
            L(@"Resolution, quality and temperature", @"解像度・画質・発熱対策"), @"display"),
        settingsLink(SKSettingsInput, @"input", settingsTitle(SKSettingsInput),
            L(@"Touch sensitivity and button layout", @"視点感度・タッチ操作・ボタン配置"), @"gamecontroller"),
        settingsLink(SKSettingsLanguageSaves, @"language", settingsTitle(SKSettingsLanguageSaves),
            L(@"Menu language, game text and autosave", @"アプリの言語・ゲーム内の字幕と音声・自動保存"), @"globe"),
        settingsLink(SKSettingsDiagnostics, @"diagnostics", settingsTitle(SKSettingsDiagnostics),
            L(@"Share logs and measure performance", @"ログの送信・性能の計測"), @"waveform.path.ecg")
    ];
}

NSArray<SKSettingsLink *> *SKSettingsShortcuts(void) {
    SKSettings *model=[SKSettings new];
    NSArray<NSIndexPath *> *actions=@[[NSIndexPath indexPathForRow:0 inSection:0],
        [NSIndexPath indexPathForRow:1 inSection:2],
        [NSIndexPath indexPathForRow:(NSInteger)graphicsRows().count+1 inSection:2]];
    NSArray *symbols=@[@"speedometer", @"rectangle.inset.filled", @"leaf"];
    NSMutableArray *links=[NSMutableArray array];
    for (NSIndexPath *action in actions) {
        NSDictionary *row=[model row:action];
        NSString *selection=settingValueSummary(row,action);
        if ([row[@"key"] isEqualToString:@"fps"] && value(@"fps",0)>0)
            selection=[selection stringByAppendingString:@" FPS"];
        SKSettingsLink *link=settingsLink(SKSettingsDisplay, row[@"key"], row[@"title"], selection, symbols[links.count]);
        link.action=action;
        [links addObject:link];
    }
    return links;
}

NSArray<SKSettingsLink *> *SKSettingsSearchLinks(NSArray<SKSettingsLink *> *categories) {
    NSMutableArray<SKSettingsLink *> *links=[categories mutableCopy];
    SKSettings *model=[SKSettings new];
    for (NSNumber *number in @[@(SKSettingsDisplay), @(SKSettingsInput), @(SKSettingsLanguageSaves),
                               @(SKSettingsDiagnostics), @(SKSettingsAdvancedGraphics), @(SKSettingsAdvancedDiagnostics)]) {
        SKSettingsPage page=number.integerValue;
        NSString *symbol=page==SKSettingsAdvancedGraphics ? @"display" : page==SKSettingsAdvancedDiagnostics ? @"waveform.path.ecg" : categories[page-1].symbol;
        for (NSNumber *section in settingsSections(page)) {
            for (NSIndexPath *action in settingsActions(section.integerValue)) {
                if (action.section==10) continue; // The advanced screen's own controls are indexed below.
                NSString *key=nil, *title=settingsActionTitle(action);
                if (action.section==5 && action.row==1) {
                    // Its live list of available languages consults installed MODs.
                    // Searching only needs the title and must not access game files.
                    key=@"game_text"; title=L(@"Game text — after restart", @"ゲームのテキスト — 次回起動");
                } else if (!title) {
                    NSDictionary *row=[model row:action];
                    key=row[@"key"]; title=row[@"title"];
                }
                if (!title.length) continue;
                if (!key) key=[NSString stringWithFormat:@"action-%ld-%ld", (long)action.section, (long)action.row];
                SKSettingsLink *link=settingsLink(page, key, title, settingsTitle(page), symbol);
                link.action=action;
                [links addObject:link];
            }
        }
    }
    // These open and reveal a real hub row without switching profiles or importing anything.
    NSArray *modRows=@[
        @[@"profile", @"mod-hub-profile", L(@"Profile for next launch", @"次回起動のプロファイル")],
        @[@"imports", @"mod-hub-import-archive", L(@"Add an archive or character preset", @"アーカイブ・キャラクタープリセットを追加")],
        @[@"folder", @"mod-hub-import-folder", L(@"Add a folder", @"フォルダを追加")],
        @[@"packages", @"mod-hub-packages", L(@"Installed MODs", @"導入済みMOD")],
        @[@"order", @"mod-hub-plugin-order", L(@"Plugin order", @"プラグインの並び")],
        @[@"conflicts", @"mod-hub-conflicts", L(@"Conflicts", @"競合")],
        @[@"save-check", @"mod-hub-saves", L(@"Save check", @"セーブの確認")],
        @[@"meshes", @"mod-mesh-optimize", L(@"Optimize meshes", @"メッシュの最適化")],
        @[@"textures", @"mod-optimization-options", L(@"Texture & mesh optimization", @"テクスチャとメッシュの最適化")],
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        @[@"mod-hooks", @"mod-hub-features", L(@"MOD features", @"MODの機能")],
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
        @[@"dll", @"mod-hub-dll", L(@"DLL Compatibility", @"DLL互換性診断")],
#endif
    ];
    for (NSArray<NSString *> *entry in modRows) {
        SKSettingsLink *link=settingsLink(SKSettingsMods, entry[0], entry[2], settingsTitle(SKSettingsMods), @"shippingbox");
        link.modRow=entry[1];
        [links addObject:link];
    }
    return links;
}

void SKSettingsHomeVisibility(BOOL visible) { shaderSettingsPermission(visible); }
void SKSettingsClearInput(void) { [overlay clearInput]; }

UIViewController *SKSettingsDestination(SKSettingsLink *link) {
    if (link.page==SKSettingsMods)
        return link.modRow ? skyrim_mods_hub_controller_focusing(link.modRow) : skyrim_mods_hub_controller();
    SKSettings *page=[[SKSettings alloc] initWithStyle:UITableViewStyleInsetGrouped];
    page.page=(SKSettingsPage)link.page;
    if (link.action) [page revealSettingsAction:link.action];
    return page;
}

@implementation SKOverlay
- (UIButton *)utility:(NSString *)symbol label:(NSString *)label action:(SEL)action {
    UIButton *b=[UIButton buttonWithType:UIButtonTypeSystem];
    if (symbol) [b setImage:[UIImage systemImageNamed:symbol] forState:UIControlStateNormal];
    b.tintColor=UIColor.whiteColor; b.accessibilityLabel=label;
    b.backgroundColor=[UIColor colorWithWhite:.1 alpha:.75]; b.layer.cornerRadius=10;
    if(action) [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [self addSubview:b];
    return b;
}
- (void)refreshLanguage {
    [self updateControllerOverlay];
    self.touchMenusEnabled=value(@"menuTouch",1)!=0;
    if (!self.touchMenusEnabled && self.showCompactPad) {
        [self clearInput];
        self.showCompactPad=NO;
    }
    [self updateTouchMenu];
    NSArray *labels=@[L(@"Up",@"上"),L(@"Down",@"下"),L(@"Left",@"左"),L(@"Right",@"右"),
        L(@"System menu",@"システムメニュー"),L(@"Wait",@"待機"),L(@"Sneak",@"隠密"),L(@"Change view",@"視点切替"),
        L(@"Sprint / left shoulder",@"走る／左ショルダー"),L(@"Shout / right shoulder",@"シャウト／右ショルダー"),@"",@"",
        L(@"Use / confirm",@"使う／決定"),L(@"Menu / back",@"メニュー／戻る"),L(@"Draw / sheathe weapon",@"武器を構える／しまう"),
        L(@"Jump",@"ジャンプ"),L(@"Left hand / block",@"左手／防御"),L(@"Right hand / attack",@"右手／攻撃"),L(@"Move",@"移動"),L(@"Use both hands",@"左右の手を同時に使う")];
    for(SKPadControl *c in self.controls) {
        if(c.code==SKYRIM_PAD_BOTH_HANDS) c.caption=L(@"L+R",@"両手");
        c.accessibilityLabel=[NSString stringWithFormat:@"%@ %@",labels[c.code],c.caption];
        c.accessibilityLanguage=SKUILanguageCode(SKUILanguageFromPreference(settings[@"language"]));
        [c setNeedsDisplay];
    }
    self.settingsButton.accessibilityLabel=self.editing ? L(@"Finish layout",@"配置完了") : L(@"Settings",@"設定");
    [self.settingsButton setImage:[UIImage systemImageNamed:self.editing ? @"checkmark" : @"gearshape"] forState:UIControlStateNormal];
    self.saveButton.accessibilityLabel=L(@"Quick save",@"クイック保存");
    self.keyboardButton.accessibilityLabel=L(@"Keyboard",@"文字入力");
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    self.appearanceEntry=SKYRIM_ECE_ENTRY_NONE;
    [self updateAppearanceEntry];
#endif
    self.menuPadButton.accessibilityLabel=self.showCompactPad ? L(@"Show all controls",@"すべての操作を表示") : L(@"Show menu controls",@"メニュー操作を表示");
}
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        self.backgroundColor=UIColor.clearColor; self.opaque=NO; self.multipleTouchEnabled=YES;
        self.autoresizingMask=UIViewAutoresizingFlexibleWidth|UIViewAutoresizingFlexibleHeight;
        self.controls=[NSMutableArray array]; self.positions=[NSMutableDictionary dictionary];
        id saved=[NSUserDefaults.standardUserDefaults dictionaryForKey:@"mobile-layout-v1"];
        if ([saved isKindOfClass:NSDictionary.class]) [self.positions addEntriesFromDictionary:saved];
        NSArray *captions=@[@"↑",@"↓",@"←",@"→",@"START",@"BACK",@"L3",@"R3",@"LB",@"RB",@"",@"",@"A",@"B",@"X",@"Y",@"LT",@"RT",@"",@"L+R"];
        NSArray *symbols=@[@"arrowtriangle.up.fill",@"arrowtriangle.down.fill",@"arrowtriangle.left.fill",@"arrowtriangle.right.fill",
            @"line.3.horizontal",@"clock",@"figure.walk",@"eye",@"figure.run",@"waveform",@"",@"",
            @"hand.tap",@"arrow.uturn.backward",@"shield.lefthalf.filled",@"arrow.up",@"hand.raised",@"scope",@"",@"hands.sparkles"];
        NSDictionary *menuSymbols=@{@(SKYRIM_PAD_LB):@"chevron.left.2",@(SKYRIM_PAD_RB):@"chevron.right.2",
                                    @(SKYRIM_PAD_A):@"checkmark",@(SKYRIM_PAD_B):@"arrow.uturn.backward",
                                    @(SKYRIM_PAD_LT):@"l.circle",@(SKYRIM_PAD_RT):@"r.circle"};
        for (NSInteger i=0;i<captions.count;++i) {
            if (i==10 || i==11) continue;
            SKPadControl *c=[[SKPadControl alloc] initWithFrame:CGRectZero]; c.code=i; c.caption=captions[i];
            c.accessibilityIdentifier=[NSString stringWithFormat:@"skyrim-pad-%ld",(long)i];
            c.accessibilityTraits=i==SKYRIM_PAD_MOVE ? UIAccessibilityTraitAllowsDirectInteraction : UIAccessibilityTraitButton;
            NSString *menuSymbol=menuSymbols[@(i)];
            if (menuSymbol) c.menuSymbol=[[UIImage systemImageNamed:menuSymbol] imageWithTintColor:UIColor.whiteColor renderingMode:UIImageRenderingModeAlwaysOriginal];
            if([symbols[i] length]) c.symbol=[[UIImage systemImageNamed:symbols[i]] imageWithTintColor:UIColor.whiteColor renderingMode:UIImageRenderingModeAlwaysOriginal];
            UIPanGestureRecognizer *pan=[[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(moveControl:)]; pan.enabled=NO; [c addGestureRecognizer:pan];
            [self.controls addObject:c]; [self addSubview:c];
        }
        self.settingsButton=[self utility:@"gearshape" label:L(@"Settings", @"設定") action:@selector(openSettings)];
        self.saveButton=[self utility:@"square.and.arrow.down" label:L(@"Quick save", @"クイック保存") action:@selector(quicksave)];
        self.keyboardButton=[self utility:@"keyboard" label:L(@"Keyboard", @"文字入力") action:@selector(keyboard)];
        self.menuPadButton=[self utility:@"gamecontroller" label:L(@"Show menu controls", @"メニュー操作を表示") action:@selector(toggleMenuPad)];
        self.menuPadButton.accessibilityIdentifier=@"skyrim-pad-layout";
        self.settingsButton.accessibilityIdentifier=@"skyrim-pad-settings";
        self.saveButton.accessibilityIdentifier=@"skyrim-pad-save";
        self.keyboardButton.accessibilityIdentifier=@"skyrim-pad-keyboard";
        self.menuPadButton.hidden=YES;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        self.appearanceButton=[self utility:nil label:L(@"Edit appearance", @"外見を編集") action:@selector(openAppearance)];
        self.appearanceButton.hidden=YES;
        self.appearanceButton.titleLabel.font=[UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
        self.appearanceButton.titleLabel.numberOfLines=2;
        self.appearanceButton.titleLabel.textAlignment=NSTextAlignmentCenter;
        self.appearanceButton.accessibilityIdentifier=@"ece-game-entry";
        self.appearanceOptions=[self utility:@"ellipsis.circle" label:L(@"Appearance options", @"外見のオプション") action:NULL];
        self.appearanceOptions.accessibilityIdentifier=@"ece-appearance-options";
        self.appearanceOptions.showsMenuAsPrimaryAction=YES;
        self.appearanceOptions.hidden=YES;
#endif
        [self refreshLanguage];
        self.hud=[UILabel new]; self.hud.font=[UIFont monospacedDigitSystemFontOfSize:11 weight:UIFontWeightMedium];
        self.hud.textColor=UIColor.whiteColor; self.hud.backgroundColor=[UIColor colorWithWhite:0 alpha:.5]; self.hud.layer.cornerRadius=5; self.hud.clipsToBounds=YES; [self addSubview:self.hud];
        self.notice=[UILabel new]; self.notice.font=[UIFont systemFontOfSize:13 weight:UIFontWeightMedium]; self.notice.textColor=UIColor.whiteColor;
        self.notice.backgroundColor=[UIColor colorWithWhite:0 alpha:.8]; self.notice.textAlignment=NSTextAlignmentCenter; self.notice.numberOfLines=2; self.notice.hidden=YES; [self addSubview:self.notice];
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(resignActive:) name:UIApplicationWillResignActiveNotification object:nil];
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(becomeActive:) name:UIApplicationDidBecomeActiveNotification object:nil];
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(enterBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    }
    return self;
}
- (BOOL)compactMenu {
    return self.touchMenus && self.touchMenusEnabled && self.showCompactPad && !self.editing && !self.controllerControlsHidden;
}
- (void)updateControllerOverlay {
    const BOOL hide = !self.editing && value(@"hideTouchWithController",1)!=0 && skyrim_ios_controller_ready();
    if (hide == self.controllerControlsHidden) return;
    [self clearInput];
    self.controllerControlsHidden = hide;
    [self setNeedsLayout];
}
- (void)updateTouchMenu {
    SkyrimTouchMenu state = self.editing ? (SkyrimTouchMenu){0} : touchMenuState();
    if (state.menus == self.touchMenus) return;
    [self clearInput];
    self.touchMenus = state.menus;
    self.listNavigation = state.list_navigation;
    self.showCompactPad = NO;
    self.menuPadButton.accessibilityLabel=L(@"Show menu controls", @"メニュー操作を表示");
    [self setNeedsLayout];
}
- (void)toggleMenuPad {
    if (!self.touchMenusEnabled || !self.touchMenus || self.editing || self.controllerControlsHidden) return;
    [self clearInput];
    self.showCompactPad=!self.showCompactPad;
    [self refreshLanguage];
    [self setNeedsLayout];
}
- (void)placeMenuControls:(CGRect)area {
    /* Two narrow, centered rails leave the header and footer free, even with
     * an asymmetric safe area. The gameplay layout remains individually editable. */
    void (^place)(UIView *,unsigned)=^(UIView *view,unsigned control) {
        SkyrimMenuButtonRect r;
        view.hidden=!skyrim_mobile_menu_rect(control,area.size.width,area.size.height,&r);
        if (!view.hidden) view.frame=CGRectMake(area.origin.x+r.x,area.origin.y+r.y,r.side,r.side);
    };
    place(self.settingsButton,SKYRIM_MENU_SETTINGS);
    place(self.menuPadButton,SKYRIM_MENU_EXPAND);
    for (SKPadControl *c in self.controls) {
        place(c,(unsigned)c.code);
    }
}
- (void)layoutSubviews {
    [super layoutSubviews];
    static const float xy[SKYRIM_PAD_CONTROL_COUNT][2]={{.34,.60},{.34,.80},{.29,.70},{.39,.70},{.62,.07},{.48,.07},{.34,.94},{.70,.94},{.12,.36},{.75,.36},{0,0},{0,0},{.87,.79},{.94,.61},{.80,.61},{.87,.43},{.77,.19},{.93,.19},{.13,.73},{.63,.45}};
    CGRect area=UIEdgeInsetsInsetRect(self.bounds,self.safeAreaInsets);
    const BOOL compact=[self compactMenu];
    CGFloat base=clamp(area.size.height*.13,40,58)*clamp(value(@"size",1),.8,1.4);
    for (SKPadControl *c in self.controls) {
        c.hidden=self.controllerControlsHidden;
        if (c.hidden) continue;
        c.menuStyle=compact;
        c.alpha=self.editing ? 1 : clamp(value(@"opacity",.8),.25,1);
        [c setNeedsDisplay];
        if (compact) continue;
        CGFloat x=xy[c.code][0],y=xy[c.code][1]; id point=self.positions[@(c.code).stringValue];
        if ([point isKindOfClass:NSArray.class] && [point count]==2 && [point[0] isKindOfClass:NSNumber.class] && [point[1] isKindOfClass:NSNumber.class] && isfinite([point[0] doubleValue]) && isfinite([point[1] doubleValue])) {x=[point[0] doubleValue];y=[point[1] doubleValue];}
        CGFloat w=c.code==SKYRIM_PAD_MOVE ? base*2.2 : c.code==4 || c.code==5 ? base*1.15 : base;
        CGFloat h=c.code==SKYRIM_PAD_MOVE ? w : base;
        CGFloat cx=clamp(area.origin.x+x*area.size.width,area.origin.x+w/2,CGRectGetMaxX(area)-w/2);
        CGFloat cy=clamp(area.origin.y+y*area.size.height,area.origin.y+h/2,CGRectGetMaxY(area)-h/2);
        c.frame=CGRectMake(cx-w/2,cy-h/2,w,h);
    }
    CGFloat y=area.origin.y+5;
    self.saveButton.frame=CGRectMake(area.origin.x+6,y,44,44);
    self.keyboardButton.frame=CGRectMake(area.origin.x+58,y,44,44);
    self.settingsButton.hidden=NO;
    self.settingsButton.frame=CGRectMake(CGRectGetMaxX(area)-50,y,44,44);
    self.menuPadButton.hidden=!self.touchMenusEnabled || !self.touchMenus || self.editing || self.controllerControlsHidden;
    self.menuPadButton.frame=CGRectMake(CGRectGetMaxX(area)-100,y,44,44);
    self.saveButton.hidden=self.keyboardButton.hidden=compact;
    self.hud.hidden=compact || value(@"hud",1)==0;
    self.hud.frame=CGRectMake(area.origin.x+6,y+50,230,22);
    self.notice.frame=CGRectMake(area.origin.x+area.size.width*.22,compact ? CGRectGetMidY(area)-26 : CGRectGetMaxY(area)-64,area.size.width*.56,52);
    if (compact) [self placeMenuControls:area];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    CGFloat start=CGRectGetMinX(area)+(compact ? 6 : 110);
    CGFloat width=MIN(158,MAX(44,CGRectGetMinX(area)+area.size.width*.43-start-50));
    BOOL icon=width<82;
    if(icon!= (self.appearanceButton.currentImage!=nil)) {
        [self.appearanceButton setImage:icon ? [UIImage systemImageNamed:@"person.crop.circle"] : nil forState:UIControlStateNormal];
        [self.appearanceButton setTitle:icon ? nil : self.appearanceButton.accessibilityLabel forState:UIControlStateNormal];
    }
    self.appearanceButton.frame=CGRectMake(start,y,width,44);
    self.appearanceOptions.frame=CGRectMake(CGRectGetMaxX(self.appearanceButton.frame)+4,y,44,44);
#endif
    [self logLayout];
}
/* Numbers only, once per distinct layout: where the top-edge controls end, to tell
 * the overlay apart from the game's own menu scaling when a menu looks clipped. */
- (void)logLayout {
    UIEdgeInsets safe=self.safeAreaInsets;
    if (self.touchMenus) {
        const BOOL compact=[self compactMenu];
        CGRect a=self.settingsButton.frame, b=self.menuPadButton.frame;
        CGRect rails=CGRectUnion(a,b);
        CGFloat leftEnd = CGRectGetMaxX(a), rightStart = CGRectGetMinX(b);
        if (compact) for (SKPadControl *c in self.controls) {
            if (c.hidden) continue;
            rails = CGRectUnion(rails, c.frame);
            if (CGRectGetMidX(c.frame) < (CGRectGetMidX(a) + CGRectGetMidX(b)) / 2)
                leftEnd = MAX(leftEnd, CGRectGetMaxX(c.frame));
            else rightStart = MIN(rightStart, CGRectGetMinX(c.frame));
        }
        NSString *menuLine=[NSString stringWithFormat:@"IOS_MENU_CONTROLS schema=1 menus=%u compact=%u swipe=0 clear_x=%ld,%ld rail_y=%ld,%ld",
            self.touchMenus, (unsigned)compact,
            compact ? lround(leftEnd) : 0L, compact ? lround(rightStart) : 0L,
            compact ? lround(CGRectGetMinY(rails)) : 0L, compact ? lround(CGRectGetMaxY(rails)) : 0L];
        static NSString *lastMenuLine;
        if (![menuLine isEqualToString:lastMenuLine]) {
            lastMenuLine=menuLine;
            fprintf(stderr,"%s\n",menuLine.UTF8String);
        }
    }
    CGFloat topMax=0;
    for (SKPadControl *c in self.controls)
        if (!c.hidden && (c.code==4 || c.code==5)) topMax=MAX(topMax,CGRectGetMaxY(c.frame));
    UIView *utilities[]={self.hud,self.saveButton,self.keyboardButton,self.settingsButton,self.menuPadButton};
    for (unsigned i=0;i<sizeof(utilities)/sizeof(utilities[0]);i++)
        if (utilities[i] && !utilities[i].hidden) topMax=MAX(topMax,CGRectGetMaxY(utilities[i].frame));
    NSString *line=[NSString stringWithFormat:@"IOS_OVERLAY_LAYOUT schema=1 view_pt=%ldx%ld safe=%ld,%ld,%ld,%ld top_controls_max_y=%ld scale=%ld",
        lround(self.bounds.size.width),lround(self.bounds.size.height),lround(safe.top),lround(safe.left),lround(safe.bottom),lround(safe.right),
        lround(topMax),lround(self.window.screen.scale*100)];
    static NSString *last;
    if ([line isEqualToString:last]) return;
    last=line;
    fprintf(stderr,"%s\n",line.UTF8String);
}
- (void)message:(NSString *)text {self.notice.text=text;self.noticeUntil=mobileTime()+7;self.notice.hidden=NO;}
- (void)resignActive:(NSNotification *)note {
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    self.appearanceReviewGeneration=0;
    skyrim_ece_shortcut_cancel();
#endif
    skyrim_benchmark_cancel(skyrim_mobile_now()); skyrim_lifecycle_request(0); [self clearInput]; skyrim_pipeline_checkpoint_foreground_permission(0); skyrim_ios_metrics_active(0); preparePipelineCacheCheckpoint();
}
- (void)becomeActive:(NSNotification *)note { skyrim_lifecycle_request(menuPauseReasons == 0); finishCacheCheckpoint(cacheCheckpointTicket, 1); shaderSettingsPermission(shaderSettingsVisible); skyrim_ios_metrics_active(menuPauseReasons == 0); }
- (void)enterBackground:(NSNotification *)note { skyrim_lifecycle_did_background(); checkpointPipelineCache(); }
- (void)clearInput {
    self.lookFinger=nil;
    self.focusToken=0;
    cancelFocus();
    for (SKPadControl *c in self.controls) {c.finger=nil;c.stick=CGPointZero;[c setNeedsDisplay];}
    skyrim_mobile_clear();
}
- (BOOL)mapGamePicturePoint:(CGPoint)point x:(double *)x y:(double *)y {
    unsigned renderWidth, renderHeight;
    skyrim_benchmark_get_render_size(&renderWidth, &renderHeight);
    if (!renderWidth || !renderHeight) return !x && !y && CGRectContainsPoint(self.bounds, point);
    if (CGRectIsEmpty(self.bounds)) return NO;
    int drawableWidth = 0, drawableHeight = 0;
    skyrim_ios_drawable_size(&drawableWidth, &drawableHeight);
    SkyrimMobileViewport viewport = skyrim_mobile_viewport(drawableWidth, drawableHeight,
                                                            renderWidth, renderHeight);
    return skyrim_mobile_viewport_point(viewport, drawableWidth, drawableHeight,
        (point.x - CGRectGetMinX(self.bounds)) / CGRectGetWidth(self.bounds),
        (point.y - CGRectGetMinY(self.bounds)) / CGRectGetHeight(self.bounds), x, y);
}
- (BOOL)isGamePicturePoint:(CGPoint)point { return [self mapGamePicturePoint:point x:NULL y:NULL]; }
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (self.editing || self.controllerControlsHidden || self.lookFinger) return;
    UITouch *touch = touches.anyObject;
    CGPoint point = [touch locationInView:self];
    uint64_t token=0;
    if (self.touchMenus) {
        if (!self.listNavigation || value(@"menuFocus",0)==0 || ![self isGamePicturePoint:point]) return;
        token=focusTouchToken();
        if (!token) return;
    }
    self.lookFinger=touch;self.lookPoint=point;self.lookTime=touch.timestamp;
    self.touchOrigin=self.lookPoint;
    self.tapMovement=0;
    self.focusToken=token;
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (self.editing || !self.lookFinger || ![touches containsObject:self.lookFinger]) return;
    if (self.touchMenus) {
        if (self.focusToken) {
            CGPoint p=[self.lookFinger locationInView:self];
            self.tapMovement=fmax(self.tapMovement,hypot(p.x-self.touchOrigin.x,p.y-self.touchOrigin.y));
        }
        return;
    }
    CGPoint p=[self.lookFinger locationInView:self]; NSTimeInterval t=self.lookFinger.timestamp;
    /* Repeated/predicted timestamps cannot replace a valid velocity with zero.
     * Use the displacement across the delivered batch; do not replay coalesced
     * samples as fresh input after a game-thread stall. */
    if(t<=self.lookTime) return;
    skyrim_mobile_look(p.x-self.lookPoint.x,p.y-self.lookPoint.y,t-self.lookTime,self.bounds.size.height,clamp(value(@"sensitivity",1.5),.25,4),value(@"invert",0)!=0);
    self.lookPoint=p;self.lookTime=t;
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (!self.lookFinger || ![touches containsObject:self.lookFinger]) return;
    if (self.focusToken && self.listNavigation && touchMenuState().menus == self.touchMenus) {
        CGPoint end=[self.lookFinger locationInView:self];
        if (self.tapMovement <= 9 && hypot(end.x-self.touchOrigin.x,end.y-self.touchOrigin.y) <= 9 &&
            self.lookFinger.timestamp >= self.lookTime && self.lookFinger.timestamp-self.lookTime <= .45) {
            double x,y;
            if ([self mapGamePicturePoint:end x:&x y:&y]) postFocus(self.focusToken,x,y);
        }
    }
    self.focusToken=0;self.lookFinger=nil;skyrim_mobile_look_end();
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    if (self.lookFinger && [touches containsObject:self.lookFinger]) {self.focusToken=0;self.lookFinger=nil;skyrim_mobile_look_end();}
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
- (void)updateAppearanceEntry {
    int colorResult=skyrim_ece_hair_result();
    if (colorResult>0) [self message:L(@"Hair color applied. Save in a new slot.", @"髪色を反映しました。新しいスロットに保存してください。")];
    if (colorResult<0) [self message:L(@"Could not confirm the hair color in the current ECE quest.", @"現在のECEクエストで髪色を確認できませんでした。")];
#ifdef SKYRIM_ECE_CAMERA_UI
    if(skyrim_ece_camera_result()<0)
        [self message:L(@"The character camera is unavailable.",@"現在のキャラクター作成画面では変更できません。")];
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
    int bodyResult=skyrim_ece_body_result();
    if (bodyResult>0) [self message:L(@"Body proportions applied. Save in a new slot.",@"体型を反映しました。新しいスロットに保存してください。")];
    if (bodyResult<0) [self message:L(@"Could not confirm the change on this character.",@"現在のキャラクターへの反映を確認できませんでした。")];
#endif
    enum SkyrimEceEntry entry = self.editing || skyrim_benchmark_active() ? SKYRIM_ECE_ENTRY_NONE : skyrim_ece_shortcut_entry();
    BOOL setup=NO;
    if (entry && !skyrim_mod_ece_shortcut_available()) {
        setup=entry==SKYRIM_ECE_ENTRY_JOURNAL || entry==SKYRIM_ECE_ENTRY_FACE;
        if (!setup) entry=SKYRIM_ECE_ENTRY_NONE;
    }
    if (setup) {
        self.appearanceReviewGeneration=0;
        self.appearanceButton.hidden=NO;
        self.appearanceOptions.hidden=YES;
        if (self.appearanceSetup && self.appearanceEntry==entry) return;
        self.appearanceSetup=YES;
        self.appearanceEntry=entry;
        self.appearanceOptions.menu=nil;
        NSString *title=L(@"Set up ECE", @"ECEの設定");
        self.appearanceButton.accessibilityLabel=title;
        [self.appearanceButton setTitle:self.appearanceButton.currentImage ? nil : title forState:UIControlStateNormal];
        [self setNeedsLayout];
        return;
    }
    if (self.appearanceSetup) self.appearanceEntry=SKYRIM_ECE_ENTRY_NONE;
    self.appearanceSetup=NO;
    self.appearanceButton.hidden = entry==SKYRIM_ECE_ENTRY_NONE;
    if(!entry) self.appearanceOptions.hidden=YES;
    BOOL offerReview=NO;
    SkyrimEceView faceOwner={0};
    if(entry==SKYRIM_ECE_ENTRY_FACE) faceOwner=skyrim_ece_request_snapshot();
    if(entry==SKYRIM_ECE_ENTRY_REVIEW && self.appearanceReviewGeneration) {
        SkyrimEceView v=skyrim_ece_request_snapshot();
        offerReview=v.enabled && !v.quarantined && v.scope.profile_generation==self.appearanceReviewGeneration &&
            !skyrim_ece_shortcut_review_height() && !self.window.rootViewController.presentedViewController;
        self.appearanceReviewGeneration=0;
    } else if(entry==SKYRIM_ECE_ENTRY_FACE && self.appearanceEntry==entry && !self.window.rootViewController.presentedViewController) {
        if(faceOwner.enabled && faceOwner.menu_open && !faceOwner.quarantined &&
           skyrim_ece_shortcut_take_editor(faceOwner.scope.profile_generation))
            [self openAppearance];
    }
    if(entry==SKYRIM_ECE_ENTRY_FACE || entry==SKYRIM_ECE_ENTRY_JOURNAL)
        self.appearanceReviewGeneration=0;
#ifdef SKYRIM_ECE_CAMERA_UI
    if(entry==SKYRIM_ECE_ENTRY_FACE) {
        SkyrimEceView owner=faceOwner, old=self.cameraMenuOwner;
        if(entry==self.appearanceEntry && owner.scope.menu_generation==old.scope.menu_generation &&
           owner.scope.profile_generation==old.scope.profile_generation && owner.player_race==old.player_race &&
           owner.player_female==old.player_female && owner.menu_open==old.menu_open) return;
        self.cameraMenuOwner=owner;
    } else
#endif
    if (entry==self.appearanceEntry && !offerReview) return;
    self.appearanceEntry=entry;
    NSString *label=entry==SKYRIM_ECE_ENTRY_REVIEW ? L(@"Run showracemenu", @"showracemenu を実行") : L(@"Edit appearance", @"外見を編集");
    if (entry==SKYRIM_ECE_ENTRY_REVIEW && skyrim_ece_shortcut_review_height())
        label=L(@"Confirm player height", @"身長の変更を確認");
    if (entry==SKYRIM_ECE_ENTRY_JOURNAL) {
        __weak typeof(self) weakSelf=self;
        UIAction *height=[UIAction actionWithTitle:L(@"Player height", @"プレイヤーの身長")
            image:[UIImage systemImageNamed:@"ruler"] identifier:nil handler:^(__unused UIAction *action) {
                [weakSelf editPlayerHeight];
            }];
        UIAction *hair=[UIAction actionWithTitle:L(@"Custom hair color", @"髪色を自由に選ぶ")
            image:[UIImage systemImageNamed:@"eyedropper"] identifier:nil handler:^(__unused UIAction *action) {
                [weakSelf editPlayerHairColor];
            }];
        NSMutableArray<UIMenuElement *> *actions=[@[hair,height] mutableCopy];
#ifdef SKYRIM_IOS_MOD_HOOKS
        SkyrimEceBodyView body=skyrim_ece_body_view();
        NSArray *labels=@[L(@"Head size",@"頭の大きさ"),L(@"Head position",@"頭の上下位置"),L(@"Leg length",@"脚の長さ"),
            L(@"Hand size",@"手の大きさ"),@"",@"",L(@"Shoulder width",@"肩幅"),L(@"Bow and quiver",@"弓と矢筒"),@"",
            L(@"Chest size",@"胸の大きさ"),L(@"Hip size",@"ヒップの大きさ"),@"",L(@"Waist size",@"ウエスト"),L(@"Weapon size",@"武器の大きさ")];
        NSMutableArray<UIMenuElement *> *joints=[NSMutableArray array];
        for (unsigned i=0;i<labels.count;++i) {
            if (!(body.supported & (1u<<i))) continue;
            NSString *label=labels[i];
            UIAction *joint=[UIAction actionWithTitle:label image:nil identifier:nil handler:^(__unused UIAction *action) {
                [weakSelf editBodyProportion:902+i title:label view:body];
            }];
            [joints addObject:joint];
        }
        NSArray<NSString *> *headings=@[L(@"Body",@"体"),L(@"Arms",@"腕"),L(@"Chest",@"胸"),L(@"Hips",@"腰"),L(@"Weapons",@"武器")];
        NSMutableArray<NSMutableArray<UIAction *> *> *groups=[NSMutableArray array];
        for(NSUInteger i=0;i<headings.count;++i) [groups addObject:[NSMutableArray array]];
        for(unsigned i=0;i<body.options;++i) {
            unsigned id,group;const char *key;
            if(!skyrim_ece_body_option(body,i,&id,&key,&group) || group>=groups.count) continue;
            NSString *label=(id>=902 && id<=915) ? labels[id-902] : [self eceBodyLabel:@(key)];
            UIAction *item=[UIAction actionWithTitle:label image:nil identifier:nil handler:^(__unused UIAction *action) {
                [weakSelf editBodyProportion:id title:label view:body];
            }];
            [groups[group] addObject:item];
        }
        for(NSUInteger i=0;i<groups.count;++i) {
            if(!groups[i].count) continue;
            if(body.options<=14) [joints addObjectsFromArray:groups[i]];
            else [joints addObject:[UIMenu menuWithTitle:headings[i] children:groups[i]]];
        }
        if (joints.count) [actions addObject:[UIMenu menuWithTitle:L(@"Body proportions",@"体型の調整") children:joints]];
#endif
        self.appearanceOptions.menu=[UIMenu menuWithTitle:@"" children:actions];
#ifdef SKYRIM_ECE_CAMERA_UI
    } else if(entry==SKYRIM_ECE_ENTRY_FACE) {
        self.appearanceOptions.menu=[UIMenu menuWithTitle:@"" children:@[[self characterLightMenu],
            [self characterZoomMenu],[self characterOrbitMenu]]];
#endif
    } else {
        self.appearanceOptions.menu=nil;
    }
    self.appearanceOptions.hidden=self.appearanceOptions.menu==nil;
    self.appearanceOptions.accessibilityLabel=L(@"Appearance options", @"外見のオプション");
    self.appearanceButton.accessibilityLabel=label;
    [self.appearanceButton setTitle:self.appearanceButton.currentImage ? nil : label forState:UIControlStateNormal];
    [self setNeedsLayout];
    if (offerReview) [self openAppearance];
}
#ifdef SKYRIM_ECE_CAMERA_UI
- (UIAction *)cameraAction:(NSString *)title control:(SkyrimEceCameraControl)kind value:(int)value {
    __weak typeof(self) weakSelf=self;
    SkyrimEceView owner=self.cameraMenuOwner;
    return [UIAction actionWithTitle:title image:nil identifier:nil handler:^(__unused UIAction *action) {
        if(!skyrim_ece_camera_request(owner,kind,value))
            [weakSelf message:L(@"The character camera is unavailable.",@"現在のキャラクター作成画面では変更できません。")];
    }];
}
- (UIMenu *)characterLightMenu {
    NSArray<NSString *> *names=@[L(@"Ambient light",@"環境光のみ"),L(@"White · far",@"白色・遠く"),
        L(@"Warm · far",@"暖色・遠く"),L(@"White · near",@"白色・近く"),L(@"Warm · near",@"暖色・近く")];
    NSMutableArray<UIAction *> *items=[NSMutableArray array];
    for(NSUInteger i=0;i<names.count;++i) [items addObject:[self cameraAction:names[i] control:SKYRIM_ECE_LIGHT value:(int)i]];
    return [UIMenu menuWithTitle:L(@"Character lighting",@"キャラクターの照明") children:items];
}
- (UIMenu *)characterOrbitMenu {
    return [UIMenu menuWithTitle:L(@"Camera direction",@"カメラの向き") children:@[
        [self cameraAction:L(@"Look left",@"左を向く") control:SKYRIM_ECE_PAN_X value:-5],
        [self cameraAction:L(@"Look right",@"右を向く") control:SKYRIM_ECE_PAN_X value:5],
        [self cameraAction:L(@"Look up",@"上を向く") control:SKYRIM_ECE_PAN_Y value:5],
        [self cameraAction:L(@"Look down",@"下を向く") control:SKYRIM_ECE_PAN_Y value:-5],
        [self cameraAction:L(@"Center camera",@"正面に戻す") control:SKYRIM_ECE_CENTER value:0]]];
}
- (UIMenu *)characterZoomMenu {
    __weak typeof(self) weakSelf=self;
    SkyrimEceView owner=self.cameraMenuOwner;
    UIAction *fov=[UIAction actionWithTitle:L(@"Field of view",@"視野角") image:nil identifier:nil
        handler:^(__unused UIAction *action) { [weakSelf editCharacterFov:owner]; }];
    return [UIMenu menuWithTitle:L(@"Camera zoom",@"カメラの距離") children:@[
        [self cameraAction:L(@"Full body",@"全身") control:SKYRIM_ECE_ZOOM value:0],
        [self cameraAction:L(@"Face",@"顔") control:SKYRIM_ECE_ZOOM value:1],
        [self cameraAction:L(@"Close-up",@"クローズアップ") control:SKYRIM_ECE_ZOOM value:2],fov]];
}
- (void)editCharacterFov:(SkyrimEceView)shown {
    UIViewController *root=self.window.rootViewController;
    if(!root || root.presentedViewController || !shown.menu_open) return;
    [self clearInput];
    NSString *hint=L(@"Enter a field of view from 5° to 120°.",@"視野角を5°〜120°の範囲で入力してください。");
    UIAlertController *dialog=[UIAlertController alertControllerWithTitle:L(@"Field of view",@"視野角")
        message:hint preferredStyle:UIAlertControllerStyleAlert];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.keyboardType=UIKeyboardTypeNumberPad; field.placeholder=@"5–120";
        field.accessibilityIdentifier=@"ece-character-fov";
    }];
    __weak UIAlertController *weakDialog=dialog;
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Apply",@"適用") style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *action) {
        NSScanner *scan=[NSScanner scannerWithString:weakDialog.textFields.firstObject.text ?: @""];
        NSInteger value=0;
        if(![scan scanInteger:&value] || !scan.isAtEnd || value<5 || value>120) { [self message:hint]; return; }
        if(!skyrim_ece_camera_request(shown,SKYRIM_ECE_FOV,(int)value))
            [self message:L(@"The character camera is unavailable.",@"現在のキャラクター作成画面では変更できません。")];
    }]];
    [root presentViewController:dialog animated:YES completion:nil];
}
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
- (NSString *)eceBodyLabel:(NSString *)key {
    static SKUILanguage selected;
    static NSDictionary<NSString *,NSString *> *strings;
    SKUILanguage language=SKCurrentUILanguage();
    if (!strings || selected!=language) {
        NSArray *names=@[@"english",@"japanese",@"arabic",@"spanish",@"french"];
        NSString *local=names[(NSUInteger)language<names.count?(NSUInteger)language:0];
        NSMutableDictionary *map=[NSMutableDictionary dictionary];
        for (NSString *name in [local isEqual:@"english"] ? @[@"english"] : @[@"english",local]) {
            int fd=skyrim_ece_body_text_fd(name.UTF8String);
            if(fd<0) continue;
            NSFileHandle *file=[[NSFileHandle alloc] initWithFileDescriptor:fd closeOnDealloc:YES];
            NSData *data=[file readDataUpToLength:512*1024 error:NULL];
            if (!data.length) continue;
            const unsigned char *bytes=data.bytes;
            NSStringEncoding encoding=data.length>=2 && bytes[0]==0xff && bytes[1]==0xfe ?
                NSUTF16LittleEndianStringEncoding:NSUTF8StringEncoding;
            NSString *text=[[NSString alloc] initWithData:data encoding:encoding];
            [text enumerateLinesUsingBlock:^(NSString *line, __unused BOOL *stop) {
                NSRange tab=[line rangeOfString:@"\t"];
                if(tab.location!=NSNotFound && tab.location>0 && NSMaxRange(tab)<line.length)
                    map[[line substringToIndex:tab.location]]=[line substringFromIndex:NSMaxRange(tab)];
            }];
        }
        selected=language;strings=[map copy];
    }
    NSString *display=strings[key];
    if(display.length) return display;
    NSRange prefix=[key rangeOfString:@"_"];
    return prefix.location==NSNotFound ? key : [key substringFromIndex:NSMaxRange(prefix)];
}
- (void)editBodyProportion:(unsigned)part title:(NSString *)title view:(SkyrimEceBodyView)seen {
    UIViewController *root=self.window.rootViewController;
    int minimum=0,maximum=0;
    if (!root || root.presentedViewController || !skyrim_ece_body_range(seen,part,&minimum,&maximum) || skyrim_ece_shortcut_entry()!=SKYRIM_ECE_ENTRY_JOURNAL) return;
    NSString *hint=[NSString stringWithFormat:L(@"Adjustment from %d to +%d. Enter 0 for the neutral position.",
        @"%d〜+%dの範囲で調整します。標準位置は0です。"),minimum,maximum];
    UIAlertController *dialog=[UIAlertController alertControllerWithTitle:title message:hint preferredStyle:UIAlertControllerStyleAlert];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        int current=0;
        (void)skyrim_ece_body_value(seen,part,&current);
        field.text=[NSString stringWithFormat:@"%d",current];
        field.accessibilityLabel=title;
        field.keyboardType=UIKeyboardTypeNumbersAndPunctuation;
    }];
    __weak UIAlertController *weakDialog=dialog;
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Apply",@"適用") style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *action) {
        NSScanner *scanner=[NSScanner scannerWithString:weakDialog.textFields.firstObject.text ?: @""];
        NSInteger amount=0;
        if (![scanner scanInteger:&amount] || !scanner.isAtEnd || amount < minimum || amount > maximum) {
            [self message:hint];
        } else if (skyrim_ece_body_request(seen,part,(int)amount)) {
            [self message:L(@"Close the journal to apply the change.",@"ジャーナルを閉じると反映します。")];
        } else {
            [self message:L(@"Could not confirm the change on this character.",@"現在のキャラクターへの反映を確認できませんでした。")];
        }
    }]];
    [root presentViewController:dialog animated:YES completion:nil];
}
#endif
- (void)editPlayerHairColor {
    UIViewController *root=self.window.rootViewController;
    if (!root || root.presentedViewController || !skyrim_mod_ece_shortcut_available() ||
        skyrim_ece_shortcut_entry()!=SKYRIM_ECE_ENTRY_JOURNAL || self.editing || skyrim_benchmark_active()) return;
    uint64_t owner=skyrim_ece_request_snapshot().scope.profile_generation;
    [self clearInput];
    UIAlertController *dialog=[UIAlertController alertControllerWithTitle:L(@"Custom hair color", @"髪色を自由に選ぶ")
        message:L(@"Tap the color well or enter six hexadecimal digits. After applying, close the journal and wait for confirmation.",
                  @"色見本をタップするか、6桁の16進数で指定します。適用したらジャーナルを閉じ、確認表示を待ってください。")
        preferredStyle:UIAlertControllerStyleAlert];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.placeholder=@"#RRGGBB";
        field.keyboardType=UIKeyboardTypeASCIICapable;
        field.autocorrectionType=UITextAutocorrectionTypeNo;
        field.autocapitalizationType=UITextAutocapitalizationTypeAllCharacters;
        field.accessibilityIdentifier=@"ece-hair-hex";
        UIColorWell *well=[[UIColorWell alloc] initWithFrame:CGRectMake(0,0,44,44)];
        well.supportsAlpha=NO;
        well.accessibilityLabel=L(@"Custom hair color", @"髪色を自由に選ぶ");
        __weak UITextField *weakField=field;
        __weak UIColorWell *weakWell=well;
        [well addAction:[UIAction actionWithHandler:^(__unused UIAction *action) {
            UIColor *color=weakWell.selectedColor;
            if (!color) return;
            CGColorSpaceRef space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGColorRef converted=CGColorCreateCopyByMatchingToColorSpace(space,kCGRenderingIntentDefault,color.CGColor,NULL);
            CGColorSpaceRelease(space);
            if (!converted) return;
            const CGFloat *rgb=CGColorGetComponents(converted);
            if (CGColorGetNumberOfComponents(converted)>=3)
                weakField.text=[NSString stringWithFormat:@"#%02X%02X%02X",
                    (unsigned)lround(clamp(rgb[0],0,1)*255),(unsigned)lround(clamp(rgb[1],0,1)*255),
                    (unsigned)lround(clamp(rgb[2],0,1)*255)];
            CGColorRelease(converted);
        }] forControlEvents:UIControlEventValueChanged];
        field.rightView=well;
        field.rightViewMode=UITextFieldViewModeAlways;
    }];
    __weak UIAlertController *weakDialog=dialog;
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Apply", @"適用") style:UIAlertActionStyleDefault
        handler:^(__unused UIAlertAction *action) {
            NSString *input=[weakDialog.textFields.firstObject.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
            if ([input hasPrefix:@"#"]) input=[input substringFromIndex:1];
            unsigned rgb=0;
            NSCharacterSet *invalid=[[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdefABCDEF"] invertedSet];
            if (input.length!=6 || [input rangeOfCharacterFromSet:invalid].location!=NSNotFound ||
                ![[NSScanner scannerWithString:input] scanHexInt:&rgb]) {
                [self message:L(@"Enter a six-digit color, such as #804020.", @"#804020 のように6桁の色を入力してください。")];
            } else if (skyrim_mod_ece_shortcut_available() && skyrim_ece_request_hair_rgb(owner,rgb)) {
                [self message:L(@"Close the journal to apply the hair color.", @"ジャーナルを閉じると髪色を反映します。")];
            } else {
                [self message:L(@"Could not confirm the hair color in the current ECE quest.", @"現在のECEクエストで髪色を確認できませんでした。")];
            }
        }]];
    [root presentViewController:dialog animated:YES completion:nil];
}
- (void)editPlayerHeight {
    UIViewController *root=self.window.rootViewController;
    if (!root || root.presentedViewController || !skyrim_mod_ece_shortcut_available() ||
        skyrim_ece_shortcut_entry()!=SKYRIM_ECE_ENTRY_JOURNAL || self.editing || skyrim_benchmark_active()) return;
    [self clearInput];
    unsigned distance=30*skyrim_ece_shortcut_slider_scale(), low=100-distance, high=100+distance;
    NSString *hint=[NSString stringWithFormat:L(@"Enter %u to %u. A value of 100 restores normal player scale. Save in a new slot after checking the change.",
        @"%u〜%uで指定します。100で元の身長に戻ります。変化を確認したら新しいセーブに保存してください。"),low,high];
    UIAlertController *dialog=[UIAlertController alertControllerWithTitle:L(@"Player height", @"プレイヤーの身長")
        message:hint
        preferredStyle:UIAlertControllerStyleAlert];
    [dialog addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.keyboardType=UIKeyboardTypeNumberPad;
        field.placeholder=[NSString stringWithFormat:@"%u–%u",low,high];
        field.accessibilityIdentifier=@"ece-player-height-percent";
    }];
    __weak UIAlertController *weakDialog=dialog;
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [dialog addAction:[UIAlertAction actionWithTitle:L(@"Continue", @"続ける") style:UIAlertActionStyleDefault
        handler:^(__unused UIAlertAction *action) {
            unsigned percent=(unsigned)customDimensionText(weakDialog.textFields.firstObject.text);
            if (percent<low || percent>high) {
                [self message:hint];
            } else if (skyrim_mod_ece_shortcut_available()) {
                skyrim_ece_shortcut_height(percent);
            }
        }]];
    [root presentViewController:dialog animated:YES completion:nil];
}
- (void)closeAppearance {
    // A full-screen presentation can detach the overlay from its window.
    UINavigationController *nav = self.appearanceNavigation;
    if (!nav.presentingViewController || nav.isBeingDismissed) return;
    [nav dismissViewControllerAnimated:YES completion:^{
        self.appearanceNavigation = nil;
        skyrim_mobile_menu_pause(SKYRIM_MENU_PAUSE_MODS, 0);
    }];
}
- (void)openAppearance {
    UIViewController *root=self.window.rootViewController;
    enum SkyrimEceEntry entry=self.appearanceEntry;
    if (!root || root.presentedViewController || entry!=skyrim_ece_shortcut_entry() ||
        entry==SKYRIM_ECE_ENTRY_NONE || self.editing || skyrim_benchmark_active()) return;
    BOOL setup=self.appearanceSetup;
    if (!setup && !skyrim_mod_ece_shortcut_available()) { [self updateAppearanceEntry]; return; }
    [self clearInput];
    if (setup || entry==SKYRIM_ECE_ENTRY_FACE) {
        __weak typeof(self) weak = self;
        void (^finish)(void)=^{ [weak closeAppearance]; };
        UIViewController *editor;
        if (setup) {
            editor=skyrim_mod_ece_setup_controller();
        } else {
            (void)skyrim_ece_shortcut_take_editor(skyrim_ece_request_snapshot().scope.profile_generation);
            editor=skyrim_mod_ece_current_editor(finish) ?: skyrim_mod_ece_presets_controller(finish);
        }
        if (!editor) return;
        UINavigationController *nav=[[UINavigationController alloc] initWithRootViewController:editor];
        self.appearanceNavigation=nav;
        nav.modalPresentationStyle=UIModalPresentationFullScreen;
        SKApplyMenuLanguage(nav);
        editor.navigationItem.leftBarButtonItem=[[UIBarButtonItem alloc] initWithTitle:L(@"Done",@"完了")
            style:UIBarButtonItemStyleDone target:self action:@selector(closeAppearance)];
        skyrim_mobile_menu_pause(SKYRIM_MENU_PAUSE_MODS, 1);
        [root presentViewController:nav animated:YES completion:nil];
    } else if (entry==SKYRIM_ECE_ENTRY_JOURNAL) {
        if(skyrim_ece_shortcut_press(entry))
            self.appearanceReviewGeneration=skyrim_ece_request_snapshot().scope.profile_generation;
    } else if (entry==SKYRIM_ECE_ENTRY_REVIEW) {
        unsigned percent=skyrim_ece_shortcut_review_height();
        NSString *title=L(@"Run showracemenu", @"showracemenu を実行");
        NSString *prompt=L(@"Continue only if the console input reads exactly showracemenu.", @"コンソールの入力欄が showracemenu だけになっていることを確認してください。");
        if (percent) {
            title=L(@"Confirm player height", @"身長の変更を確認");
            NSString *command=[NSString stringWithFormat:@"player.setscale %u.%02u",percent/100,percent%100];
            prompt=[NSString stringWithFormat:L(@"Continue only if the console input reads exactly %@.", @"コンソールの入力欄が %@ だけになっていることを確認してください。"),command];
        }
        UIAlertController *review=[UIAlertController alertControllerWithTitle:title
            message:prompt
            preferredStyle:UIAlertControllerStyleAlert];
        [review addAction:[UIAlertAction actionWithTitle:L(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel
            handler:^(__unused UIAlertAction *action){ skyrim_ece_shortcut_cancel(); }]];
        [review addAction:[UIAlertAction actionWithTitle:title style:UIAlertActionStyleDefault
            handler:^(__unused UIAlertAction *action){
                if (!skyrim_mod_ece_shortcut_available()) return;
                if (percent) skyrim_ece_shortcut_confirm_height(percent);
                else skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_REVIEW);
            }]];
        [root presentViewController:review animated:YES completion:nil];
    }
}
#endif
- (void)openSettings {
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    self.appearanceReviewGeneration=0;
    skyrim_ece_shortcut_cancel();
#endif
    [self clearInput];
    if (skyrim_benchmark_active()) { skyrim_benchmark_cancel(skyrim_mobile_now()); return; }
    if(self.editing) {[self endLayout];return;}
    UIViewController *root=self.window.rootViewController;
    if(!root || root.presentedViewController) return;
    SKSettingsHomeController *controller=[SKSettingsHomeController new];
    SKSettingsNavigation *nav=[[SKSettingsNavigation alloc] initWithRootViewController:controller];
    nav.modalPresentationStyle=(UIDevice.currentDevice.userInterfaceIdiom==UIUserInterfaceIdiomPhone)
        ? UIModalPresentationFullScreen : UIModalPresentationFormSheet;
    nav.modalInPresentation=YES;
    skyrim_mobile_menu_pause(SKYRIM_MENU_PAUSE_SETTINGS, 1);
    [root presentViewController:nav animated:YES completion:nil];
}
- (void)beginLayout {
    [self clearInput]; self.editing=YES;
    for(SKPadControl *c in self.controls) {c.editing=YES;c.gestureRecognizers.firstObject.enabled=YES;}
    [self refreshLanguage];
    self.saveButton.enabled=self.keyboardButton.enabled=NO;
    [self message:L(@"Drag controls to reposition. Tap the checkmark at the top right to save.", @"ボタンと移動スティックをドラッグ。右上のチェックマークで保存")];
    [self setNeedsLayout];
}
- (void)endLayout {
    self.editing=NO;[self clearInput];
    for(SKPadControl *c in self.controls) {c.editing=NO;c.gestureRecognizers.firstObject.enabled=NO;}
    [NSUserDefaults.standardUserDefaults setObject:self.positions forKey:@"mobile-layout-v1"];
    [self refreshLanguage];self.saveButton.enabled=self.keyboardButton.enabled=YES;
    [self message:L(@"Control layout saved.", @"ボタン配置を保存しました")];[self setNeedsLayout];
}
- (void)moveControl:(UIPanGestureRecognizer *)pan {
    if(!self.editing) return;
    UIView *c=pan.view; CGPoint d=[pan translationInView:self];[pan setTranslation:CGPointZero inView:self];
    CGRect area=UIEdgeInsetsInsetRect(self.bounds,self.safeAreaInsets);
    if(area.size.width<1 || area.size.height<1) return;
    CGPoint center=CGPointMake(clamp(c.center.x+d.x,area.origin.x+c.bounds.size.width/2,CGRectGetMaxX(area)-c.bounds.size.width/2),clamp(c.center.y+d.y,area.origin.y+c.bounds.size.height/2,CGRectGetMaxY(area)-c.bounds.size.height/2));
    c.center=center; self.positions[@(((SKPadControl *)c).code).stringValue]=@[@((center.x-area.origin.x)/area.size.width),@((center.y-area.origin.y)/area.size.height)];
}
- (void)keyboard { if (skyrim_benchmark_active()) return; [self clearInput];extern int platform_text_input(int);platform_text_input(1); }
- (NSDictionary *)saveFiles {
    NSString *path=[profilePath stringByAppendingPathComponent:@"Documents/My Games/Skyrim/Saves"];
    NSMutableDictionary *found=[NSMutableDictionary dictionary];
    for(NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:path error:NULL]) {
        if(![name.pathExtension.lowercaseString isEqualToString:@"ess"] || ![name.lowercaseString containsString:@"quicksave"]) continue;
        NSDictionary *attrs=[NSFileManager.defaultManager attributesOfItemAtPath:[path stringByAppendingPathComponent:name] error:NULL];
        if([attrs[NSFileType] isEqual:NSFileTypeRegular]) found[name]=@[attrs[NSFileModificationDate],attrs[NSFileSize]];
    }
    return found;
}
- (void)quicksave {
    if (skyrim_benchmark_active()) return;
    [self clearInput];self.saveBaseline=[self saveFiles];self.saveDeadline=mobileTime()+12;
    skyrim_mobile_quicksave_key();[self message:L(@"Quick save (F5) sent. Checking for a changed save file.", @"クイックセーブ（F5）を送信。保存ファイルの更新を確認中")];
}
@end

/* Uses the inactive-app pause: the guest's main thread parks in a live run
 * loop and GPU work is drained, so UIKit keeps the main thread to itself.
 * Never resumes while the app itself is inactive. Main thread only. */
void skyrim_mobile_menu_pause(unsigned reason, int on) {
    if (!NSThread.isMainThread) return;
    unsigned before = menuPauseReasons;
    menuPauseReasons = on ? (menuPauseReasons | reason) : (menuPauseReasons & ~reason);
    if ((before == 0) == (menuPauseReasons == 0)) return;
    if (menuPauseReasons) { [overlay clearInput]; skyrim_ios_metrics_active(0); skyrim_lifecycle_request(0); return; }
    if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;   /* becomeActive resumes */
    skyrim_lifecycle_request(1); skyrim_ios_metrics_active(1);
}
void skyrim_mobile_show_notice(NSString *text) { if (text.length) [overlay message:text]; }
NSArray<NSString *> *skyrim_mobile_loaded_plugins(void) {
    NSMutableArray *out = [NSMutableArray arrayWithObjects:@"Skyrim.esm", @"Update.esm", nil];
    /* The guest reads this profile's list. It may predate the MOD manager
     * or have been restored after a failed deployment. A stale entry is
     * only available when the running Data view contains the named file. */
    char docs[PATH_MAX], folder[PATH_MAX], path[PATH_MAX], data[PATH_MAX];
    if (!profilePath || skyrim_plugin_child_path(profilePath.fileSystemRepresentation, "Documents", docs, sizeof docs) != 1 ||
        skyrim_plugin_child_path(docs, "Skyrim", folder, sizeof folder) != 1 ||
        skyrim_plugin_child_path(folder, "plugins.txt", path, sizeof path) != 1 ||
        skyrim_plugin_child_path(modGamePath.fileSystemRepresentation, "Data", data, sizeof data) != 1) return out;
    NSString *file = [NSString stringWithUTF8String:path];
    NSDictionary *attrs = [NSFileManager.defaultManager attributesOfItemAtPath:file error:NULL];
    if (![attrs[NSFileType] isEqual:NSFileTypeRegular] || [attrs[NSFileSize] unsignedLongLongValue] > 1024 * 1024) return out;
    NSString *text = [NSString stringWithContentsOfFile:file encoding:NSWindowsCP1252StringEncoding error:NULL];
    NSMutableArray<NSString *> *requested = [NSMutableArray array];
    for (NSString *line in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString *name = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        const char *plugin = name.UTF8String;
        if (skyrim_plugin_name_valid(plugin) && !skyrim_plugin_is_base(plugin)) [requested addObject:name];
    }
    if (!requested.count) return out;
    SkyrimPluginDirectory snapshot = {0};
    BOOL indexed = requested.count > 1 && skyrim_plugin_directory_read(data, &snapshot) == 0;
    for (NSString *name in requested)
        if (indexed ? skyrim_plugin_directory_contains(&snapshot, name.UTF8String) : skyrim_plugin_file_present(data, name.UTF8String))
            [out addObject:name];
    skyrim_plugin_directory_free(&snapshot);
    return out;
}
UIViewController *skyrim_mobile_plugin_controller(void) { return [[SKMods alloc] initWithStyle:UITableViewStyleInsetGrouped]; }

void skyrim_mobile_install(void *window) {
    NSCAssert(NSThread.isMainThread,@"UIKit overlay must run on main");
    SDL_SysWMinfo info;SDL_VERSION(&info.version);
    if(!SDL_GetWindowWMInfo(window,&info) || info.subsystem!=SDL_SYSWM_UIKIT) {
        fprintf(stderr,"FATAL Cannot attach native touch controls: %s\n",SDL_GetError());abort();
    }
    UIWindow *native=info.info.uikit.window;
    hostWindow=native;
    UIView *root=native.rootViewController.view;
    if(!root) {fprintf(stderr,"FATAL SDL UIKit root view missing\n");abort();}
    overlay=[[SKOverlay alloc] initWithFrame:root.bounds];[root addSubview:overlay];
    [overlay message:L(@"Drag an empty area to look. Open the gear for sensitivity, layout and graphics.", @"空いている場所をドラッグして視点移動。右上の設定で感度・配置・画質を変更")];
    NSString *fallback = gameLanguageFallback();
    NSMutableArray *notices = [NSMutableArray array];
    for (NSString *n in @[fallback ?: @"", skyrim_mods_launch_notice() ?: @"", modNoticeText() ?: @"", skyrim_mods_save_notice() ?: @""]) if (n.length) [notices addObject:n];
    if (renderRecovery) [notices addObject:L(
        @"The previous graphics startup did not finish. Lower resolution is active. Choose a render height to try again.",
        @"前回は描画の起動が完了しなかったため、解像度を下げています。再試行するには描画の高さを選んでください。")];
    if (notices.count) [overlay message:[notices componentsJoinedByString:@"\n"]];
}

static void benchmarkTick(unsigned cap, unsigned thermal) {
    static unsigned previousCountdown;
    unsigned countdown = skyrim_benchmark_tick(skyrim_mobile_now(), cap, thermal);
    if (countdown != previousCountdown) {
        if (countdown)
            [overlay message:[NSString stringWithFormat:L(@"Benchmark starts in %u s", @"ベンチマーク開始まで%u秒"), countdown]];
        else if (skyrim_benchmark_active())
            [overlay message:L(@"Measuring · tap the gear to stop", @"計測中 · 歯車で中断")];
        previousCountdown = countdown;
    }
    SkyrimBenchmarkResult result;
    if (!skyrim_benchmark_take_result(&result)) return;
    lastBenchmark = result;
    [overlay clearInput];
    [overlay message:benchmarkSummary()];
    fprintf(stderr, "IOS_BENCHMARK schema=1 run=%u scene=%u status=%u start_ns=%llu end_ns=%llu"
                    " intervals=%u total_ns=%llu over100=%u max_ns=%llu p99_ms=%u render=%ux%u selected_height=%u"
                    " cap=%u,%u thermal=%u,%u low_power=%u seen=%u phase_ms=%u,%u,%u,%u,%u,%u,%u,%u\n",
            result.run, result.scene, result.status, (unsigned long long)result.started_ns,
            (unsigned long long)result.finished_ns, result.intervals, (unsigned long long)result.total_ns,
            result.over100, (unsigned long long)result.max_ns, result.p99_ms, result.width, result.height,
            result.selected_height, result.cap_start, result.cap_end, result.thermal_start, result.thermal_max,
            result.low_power, result.seen, result.phase_ms[0], result.phase_ms[1], result.phase_ms[2],
            result.phase_ms[3], result.phase_ms[4], result.phase_ms[5], result.phase_ms[6], result.phase_ms[7]);
}

void skyrim_mobile_tick(void) {
    if(!overlay || !NSThread.isMainThread) return;
    @autoreleasepool {
    /* SDL 2.32 replaces rootViewController.view when creating its Metal view
     * (SDL_uikitview.setSDLWindow). Reattach to that new view, not the detached
     * initial SDL view. Never derive the window from an already detached pad. */
    UIView *current=hostWindow.rootViewController.view;
    if(current && overlay.superview!=current) {
        [overlay clearInput];[overlay removeFromSuperview];
        overlay.frame=current.bounds;[current addSubview:overlay];[overlay setNeedsLayout];
    }
    /* No state capture/draw through the game's graphics pipeline. */
    if(overlay.superview.subviews.lastObject!=overlay) [overlay.superview bringSubviewToFront:overlay];
    [overlay updateTouchMenu];
    static uint64_t lastFrames,logFrames;static NSTimeInterval lastTime,lastLog,lastSaveCheck,lastCacheCheck,lastControllerCheck;
    NSTimeInterval now=mobileTime();
    if (now-lastControllerCheck>=.1) {
        lastControllerCheck=now; [overlay updateControllerOverlay];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        [overlay updateAppearanceEntry];
#endif
    }
    if(now-lastTime<.5) return;
    if (now-lastCacheCheck>=5) { lastCacheCheck=now; checkpointWhileSettingsVisible(); }
    uint64_t frames=__atomic_load_n(&frameCount,__ATOMIC_RELAXED);
    if (renderAttempt && skyrim_ios_render_size_submitted(renderWidth, renderHeight)) {
        renderAttempt = NO;
        BOOL cleared = [NSFileManager.defaultManager removeItemAtPath:renderAttemptPath() error:NULL];
        skyrim_ios_stage(cleared ? "render-confirmed" : "render-marker-unavailable");
    }
    static int lastCapture = -1;
    static int lastDrawableWidth, lastDrawableHeight, lastWindowWidth, lastWindowHeight;
    static unsigned lastRenderWidth, lastRenderHeight;
    UISceneCaptureState state = overlay.traitCollection.sceneCaptureState;
    int capture = state == UISceneCaptureStateActive;
    if (state == UISceneCaptureStateUnspecified) {
        /* SDL can create a window outside a UIKit scene. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        capture = hostWindow.screen.isCaptured;
#pragma clang diagnostic pop
    }
    if (frames) {
        int drawableWidth = 0, drawableHeight = 0, windowWidth = 0, windowHeight = 0;
        unsigned width, height;
        skyrim_benchmark_get_render_size(&width, &height);
        skyrim_ios_drawable_size(&drawableWidth, &drawableHeight);
        skyrim_ios_window_pixel_size(&windowWidth, &windowHeight);
        if (capture != lastCapture || width != lastRenderWidth || height != lastRenderHeight ||
            drawableWidth != lastDrawableWidth || drawableHeight != lastDrawableHeight ||
            windowWidth != lastWindowWidth || windowHeight != lastWindowHeight) {
            const SkyrimMobileViewport area = skyrim_mobile_viewport(drawableWidth, drawableHeight, width, height);
            fprintf(stderr, "IOS_RENDER_CAPTURE schema=2 active=%d render=%ux%u drawable=%dx%d "
                            "window=%dx%d viewport=%dx%d\n", capture, width, height,
                    drawableWidth, drawableHeight, windowWidth, windowHeight, area.width, area.height);
            lastCapture = capture;
            lastRenderWidth = width;
            lastRenderHeight = height;
            lastDrawableWidth = drawableWidth;
            lastDrawableHeight = drawableHeight;
            lastWindowWidth = windowWidth;
            lastWindowHeight = windowHeight;
        }
    }
    skyrim_mods_frame(frames);
    double fps=lastTime ? (frames-lastFrames)/(now-lastTime) : 0;
    lastFrames=frames;lastTime=now;
    NSProcessInfoThermalState thermal=NSProcessInfo.processInfo.thermalState;
    skyrim_mobile_set_thermal((unsigned)thermal);
    NSArray *names=@[L(@"Nominal", @"通常"),L(@"Fair", @"温かい"),L(@"Serious", @"高温"),L(@"Critical", @"非常に高温")];
    unsigned cap=skyrim_mobile_fps_limit();
    benchmarkTick(cap, (unsigned)thermal);
    overlay.hud.hidden=[overlay compactMenu] || value(@"hud",1)==0;
    overlay.hud.text=[NSString stringWithFormat:L(@" %.1f FPS  %@  Cap %@", @" %.1f FPS  %@  上限%@"),fps,names[MIN((NSUInteger)thermal,3)],cap ? @(cap).stringValue : @"—"];
    overlay.notice.hidden=now>overlay.noticeUntil;
    if(now-lastLog>=5) {
        uint64_t count,total,maximum,interval;
        skyrim_ios_take_frame_metrics(&count,&total,&maximum,&interval);
        double average=lastLog ? (frames-logFrames)/(now-lastLog) : 0;
        fprintf(stderr,"IOS_PERF frames=%llu fps=%.2f cap=%u thermal=%ld present_host_avg_ms=%.2f present_host_max_ms=%.2f frame_gap_max_ms=%.2f\n",(unsigned long long)frames,average,cap,(long)thermal,count ? (double)total/count/1e6 : 0,(double)maximum/1e6,(double)interval/1e6);lastLog=now;logFrames=frames;
        skyrim_perf_log_window();
        skyrim_lock_log_window();
        skyrim_device_platform_refresh();
        skyrim_device_platform_log();
    }
    if(overlay.saveDeadline && now-lastSaveCheck>=1) {
        NSDictionary *current=[overlay saveFiles];lastSaveCheck=now;
        BOOL updated=NO;
        for(NSString *name in current)
            if([current[name][1] unsignedLongLongValue]>0 && ![current[name] isEqual:overlay.saveBaseline[name]]) updated=YES;
        if(updated) {
            [overlay message:L(@"Quick save file update confirmed.", @"クイックセーブのファイル更新を確認しました")];overlay.saveDeadline=0;
        } else if(now>=overlay.saveDeadline) {
            [overlay message:L(@"Save not confirmed. Open the game menu, then SYSTEM → SAVE.", @"保存は未確認です。システム → SYSTEM → SAVEから保存してください")];overlay.saveDeadline=0;
        }
    }
    }
}
