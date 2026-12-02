/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_dll_trial.h"
#import "ui_language.h"
#include "classic_dll.h"
#include "mod_plugins.h"
#include "probe_asset_file.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

enum { MaxDllFiles = 128, MaxTrials = 16, AssetLimit = 8 << 20 };
@interface SKTrialDll : NSObject
@property(nonatomic, copy) NSString *name;
@property(nonatomic) NSUInteger root;
@property(nonatomic) SkyrimDllReport report;
@property(nonatomic) BOOL reserved;
@end
@implementation SKTrialDll
@end

static NSArray<SKTrialDll *> *files;
static NSArray<NSString *> *packageRoots;
static NSString *gameView;
static BOOL blocked;

static int OpenDirectory(const char *path) {
    if (!path) return -1;
    int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY;
#ifdef O_NOFOLLOW_ANY
    // Darwin rejects O_NOFOLLOW_ANY combined with O_NOFOLLOW.
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
    char resolved[PATH_MAX];
    if (!realpath(path, resolved) || strcmp(resolved, path)) return -1;
#endif
    return open(path, flags);
}

/* Enumerate direct children in package order. Deployment protects original
 * DLLs and may skip files, so confirm the candidate against the final view. */
static BOOL ListDlls(NSString *data, NSMutableArray<NSString *> *names) {
    const char *parent = data.fileSystemRepresentation;
    char path[2][PATH_MAX];
    for (int i = 0; i < 2; ++i) {
        int fd = OpenDirectory(parent);
        if (fd < 0) return NO;
        close(fd);
        int found = skyrim_plugin_lookup_child_path(parent, i ? "Plugins" : "SKSE", path[i], PATH_MAX);
        if (found <= 0) return found == 0;
        parent = path[i];
    }
    int fd = OpenDirectory(parent);
    if (fd < 0) return NO;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return NO; }
    BOOL ok = NO;
    for (unsigned count = 0; count <= 4096; ++count) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { ok = !errno; break; }
        const char *dot = strrchr(entry->d_name, '.');
        if (!dot || strcasecmp(dot, ".dll")) continue;
        NSString *name = [NSString stringWithUTF8String:entry->d_name];
        if (!name || names.count == MaxDllFiles) break;
        [names addObject:name];
    }
    return !closedir(dir) && ok;
}

static BOOL Reserved(NSString *key) {
    for (NSString *part in @[@"storageutil", @"papyrusutil", @"fuz", @"precache", @"chargen",
                              @"nioverride", @"safetyload", @"highheel", @"hdtphysics", @"enhancedcamera"])
        if ([key containsString:part]) return YES;
    return NO;
}

BOOL SKPlanDllTrial(NSArray<NSString *> *roots, NSString *view) {
    blocked = YES;
    if (!roots || (roots.count && !view)) return NO;
    NSMutableArray<SKTrialDll *> *plan = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    BOOL needed = NO;
    for (NSUInteger i = roots.count; i > 0; --i) {
        NSMutableArray<NSString *> *names = [NSMutableArray array];
        if (!ListDlls(roots[i - 1], names) || plan.count + names.count > MaxDllFiles) return NO;
        [names sortUsingSelector:@selector(compare:)];
        for (NSString *name in names) {
            NSString *key = name.lowercaseString;
            SKTrialDll *item = [SKTrialDll new];
            item.name = name;
            item.root = i - 1;
            item.reserved = Reserved(key);
            BOOL conflict = [seen containsObject:key];
            item.report = (SkyrimDllReport){.status = conflict ? SKYRIM_DLL_CONFLICT : SKYRIM_DLL_FAILED};
            if (!conflict && !item.reserved) needed = YES;
            [seen addObject:key];
            [plan addObject:item];
        }
    }
    files = plan;
    blocked = NO;
    if (needed) { packageRoots = [roots copy]; gameView = [view copy]; }
    return needed;
}

typedef struct {
    NSUInteger owner;
    int source, view;
    uint8_t *script;
} ScriptReader;

static bool MatchesView(int view, const char *path, const uint8_t *expected, size_t length) {
    uint8_t *deployed = NULL;
    size_t n = 0;
    bool match = length && !skse_probe_asset_read_unique(&view, path, length, &deployed, &n) &&
        n == length && !memcmp(deployed, expected, length);
    free(deployed);
    return match;
}

static bool ReadScript(void *opaque, const char *name, const void **bytes, size_t *size) {
    ScriptReader *r = opaque;
    free(r->script);
    r->script = NULL;
    *bytes = NULL;
    *size = 0;
    if (!name || !*name || strlen(name) > 240 ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != strlen(name)) return false;
    char path[272];
    snprintf(path, sizeof path, "Data/Scripts/%s.pex", name);
    const char *relative = path + 5;
    size_t length = 0;
    if (skse_probe_asset_read_unique(&r->source, relative, AssetLimit, &r->script, &length) || !length) return false;
    /* Even byte-identical scripts from a later package are not ours. */
    for (NSUInteger i = r->owner + 1; i < packageRoots.count; ++i) {
        int fd = OpenDirectory(packageRoots[i].fileSystemRepresentation);
        if (fd < 0) return false;
        uint8_t *prefix = NULL;
        size_t n;
        uint32_t status = skse_probe_asset_read_prefix_unique(&fd, relative, 1, &prefix, &n);
        free(prefix);
        close(fd);
        if (status != 2 && status != 3) return false; /* only missing file/directory */
    }
    bool matches = MatchesView(r->view, path, r->script, length);
    if (matches) { *bytes = r->script; *size = length; }
    return matches;
}

BOOL SKStartDllTrial(BOOL hooksSelected) {
    int view = hooksSelected ? OpenDirectory(gameView.fileSystemRepresentation) : -1;
    blocked = view < 0;
    unsigned attempts = 0, ready = 0;
    if (!blocked) for (SKTrialDll *item in files) {
        if (item.reserved || item.report.status == SKYRIM_DLL_CONFLICT) continue;
        if (attempts == MaxTrials || ready == SKYRIM_DLL_SLOTS) {
            item.report = (SkyrimDllReport){.status = SKYRIM_DLL_LIMIT};
            continue;
        }
        ++attempts;
        int source = OpenDirectory(packageRoots[item.root].fileSystemRepresentation);
        if (source < 0) continue;
        NSString *path = [@"SKSE/Plugins/" stringByAppendingString:item.name];
        uint8_t *dll = NULL;
        size_t size;
        uint32_t error = skse_probe_asset_read_unique(&source, path.UTF8String, AssetLimit, &dll, &size);
        if (!error && size && !MatchesView(view, [@"Data/" stringByAppendingString:path].UTF8String, dll, size)) {
            item.report = (SkyrimDllReport){.status = SKYRIM_DLL_CONFLICT};
        } else if (!error && size) {
            ScriptReader reader = {.owner = item.root, .source = source, .view = view};
            item.report = skyrim_classic_dll_prepare(dll, size, item.name.UTF8String, ReadScript, &reader);
            if (item.report.status == SKYRIM_DLL_READY) ++ready;
            free(reader.script);
        } else if (error == 223) item.report = (SkyrimDllReport){.status = SKYRIM_DLL_LIMIT};
        free(dll);
        close(source);
    }
    if (view >= 0) close(view);
    packageRoots = nil;
    gameView = nil;
    return ready != 0;
}

static NSString *T(NSString *en, NSString *ja) {
    return SKUIString(SKCurrentUILanguage(), en, ja);
}

static NSString *Reason(SkyrimDllReason reason, unsigned interfaceID) {
    switch (reason) {
    case SKYRIM_DLL_REASON_IMPORT: return T(@"Unsupported DLL dependency", @"未対応のDLL依存関係");
    case SKYRIM_DLL_REASON_ENGINE: return T(@"Unsupported game engine access", @"未対応のゲームエンジンへのアクセス");
    case SKYRIM_DLL_REASON_REGISTRATION: return T(@"Registration failed", @"登録失敗");
    case SKYRIM_DLL_REASON_TYPE: return T(@"Unsupported function signature", @"未対応の関数形式");
    case SKYRIM_DLL_REASON_CALLED_IMPORT:
        return T(@"Stopped when the DLL called an unavailable function.", @"未対応の外部関数を呼び出したため、DLLの実行を停止しました。");
    case SKYRIM_DLL_REASON_INTERFACE:
        return [NSString stringWithFormat:T(@"Unsupported SKSE interface · ID %u", @"未対応のSKSEインターフェイス · ID %u"), interfaceID];
    case SKYRIM_DLL_REASON_EXECUTION:
        return T(@"An unexpected error stopped DLL execution.", @"予期しないエラーでDLLの実行を停止しました。");
    default: return nil;
    }
}

static NSString *Status(SkyrimDllStatus status) {
    switch (status) {
    case SKYRIM_DLL_READY: return T(@"Waiting for registration", @"登録待ち");
    case SKYRIM_DLL_LINKED: return T(@"Submitted for registration", @"ゲームに登録要求済み");
    case SKYRIM_DLL_LIMIT: return T(@"Skipped · Trial limit", @"対象外 · 試験の上限");
    case SKYRIM_DLL_UNSUPPORTED: return T(@"Skipped · Unsupported DLL", @"対象外 · 未対応のDLL");
    case SKYRIM_DLL_NO_MATCH: return T(@"Skipped · No matching script functions", @"対象外 · 一致するスクリプト関数なし");
    case SKYRIM_DLL_CONFLICT: return T(@"Skipped · Conflicting provider", @"対象外 · 他の提供元と競合");
    default: return T(@"Failed", @"失敗");
    }
}

NSArray<NSString *> *SKDllTrialResults(void) {
    if (blocked) return @[T(@"Skipped · Safe mode or launch checks failed.", @"対象外 · セーフモード中か起動条件を確認できませんでした。")];
    if (!files) return @[T(@"Off at startup.", @"起動時の設定はオフでした。")];
    if (!files.count) return @[T(@"No DLLs in SKSE/Plugins of enabled mods.", @"有効なMODのSKSE/PluginsにDLLがありません。")];
    NSMutableArray *lines = [NSMutableArray array];
    for (SKTrialDll *item in files) {
        SkyrimDllReport r = item.report;
        if (r.status == SKYRIM_DLL_READY) r = skyrim_classic_dll_status(r.slot);
        NSString *status = item.reserved ? T(@"Skipped · Reserved for separate support", @"対象外 · 個別対応用") : Status(r.status);
        NSString *line = [NSString stringWithFormat:@"%u · %@\n%@", (unsigned)item.root + 1, item.name, status];
        NSString *why = Reason(r.reason, r.interface_id);
        if (why) line = [line stringByAppendingFormat:@"\n%@", why];
        if (r.missing_library[0] && r.missing_symbol[0]) {
            NSString *library = [NSString stringWithUTF8String:r.missing_library];
            NSString *symbol = [NSString stringWithUTF8String:r.missing_symbol];
            if (library && symbol) line = [line stringByAppendingFormat:@"\n%@ · %@", library, symbol];
        }
        if (r.deferred) {
            line = [line stringByAppendingFormat:T(@"\nUnavailable imported functions · %u", @"\n未対応の外部関数 · %u個"), r.deferred];
            if (r.status == SKYRIM_DLL_READY || r.status == SKYRIM_DLL_LINKED)
                line = [line stringByAppendingFormat:@"\n%@", T(@"Partial support · Calling any of these stops this DLL.",
                    @"一部対応 · これらの関数を呼び出すと、このDLLの実行を停止します。")];
        }
        if (r.functions || r.skipped || r.calls || r.errors)
            line = [line stringByAppendingFormat:T(@"\nFunctions %u · Skipped %u · Calls %u · Errors %u",
                @"\n関数 %u · 対象外 %u · 呼び出し %u · エラー %u"), r.functions, r.skipped, r.calls, r.errors];
        [lines addObject:line];
    }
    return lines;
}
