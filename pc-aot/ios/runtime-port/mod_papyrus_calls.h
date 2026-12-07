/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>

enum { SKYRIM_PAPYRUS_CALL_ROWS = 128 };
typedef struct {
    const char *script;
    char name[128];
    unsigned arity;
    bool modeled, native;
} SkyrimPapyrusCall;

typedef struct {
    unsigned checked, archived, skipped, count;
    bool incomplete;
    SkyrimPapyrusCall calls[SKYRIM_PAPYRUS_CALL_ROWS];
} SkyrimPapyrusCalls;

typedef enum {
    PAPYRUS_UNEXPLAINED, PAPYRUS_UNSUPPORTED_NATIVE, PAPYRUS_UNRESOLVED, PAPYRUS_ARGUMENT_COUNT,
    PAPYRUS_OTHER_PROFILE, PAPYRUS_SWITCH_OFF, PAPYRUS_SAFE_MODE, PAPYRUS_PLUGIN_LIST,
    PAPYRUS_NAMED_PROFILE, PAPYRUS_NO_PROVIDER, PAPYRUS_NO_HOOK, PAPYRUS_GAME_IDENTITY,
    PAPYRUS_NO_DLL, PAPYRUS_NO_JSON_SCRIPT, PAPYRUS_UNVERIFIED_PAIR, PAPYRUS_PAIR_API,
    PAPYRUS_UTIL_SCRIPT, PAPYRUS_STORAGE_SCRIPT, PAPYRUS_SCRIPT_API, PAPYRUS_STORAGE_LANGUAGE,
    PAPYRUS_STORAGE_SAVE, PAPYRUS_REQUESTED, PAPYRUS_STATUS_COUNT
} SkyrimPapyrusCallStatus;

/* Startup evidence is collected from the deployed view on the main thread. */
typedef struct {
    bool captured, settings_ready;
    SkyrimPapyrusCallStatus common, util, storage;
} SkyrimPapyrusLaunch;

SkyrimPapyrusCallStatus skyrim_papyrus_call_status(const SkyrimPapyrusCall *call, bool known_name,
    bool requested, bool same_profile, const SkyrimPapyrusLaunch *launch);

/* Advisory inventory for one canonical package Data directory. No runtime
 * lookup. Direct Scripts PEX only, loose or in root-level LE BSAs.
 * Includes overridden copies. archived is a subset of checked. */
typedef bool (*SkyrimPapyrusModels)(const char *, const char *, unsigned);
void skyrim_papyrus_calls(const char *data, SkyrimPapyrusModels models, SkyrimPapyrusCalls *out);
