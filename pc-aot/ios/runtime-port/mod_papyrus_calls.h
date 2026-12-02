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

/* Advisory inventory for one canonical package Data directory. No runtime
 * lookup. Direct Scripts PEX only, loose or in root-level LE BSAs.
 * Includes overridden copies. archived is a subset of checked. */
typedef bool (*SkyrimPapyrusModels)(const char *, const char *, unsigned);
void skyrim_papyrus_calls(const char *data, SkyrimPapyrusModels models, SkyrimPapyrusCalls *out);
