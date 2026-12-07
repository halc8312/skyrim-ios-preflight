/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Potential native bindings in this build. A match says nothing about
 * activation, argument values or which package wins a conflict. */
bool skyrim_papyrusutil_models_method(const char *script, const char *name, unsigned arity);
bool skyrim_papyrusutil_models_name(const char *script, const char *name);
/* The immutable request prepared for this launch, before the game binds it. */
bool skyrim_papyrusutil_requested_method(const char *script, const char *name, unsigned arity);
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
/* Process-wide counts. Lists are included in global and player totals.
 * No keys, values, identities or package names are retained. */
typedef struct {
    unsigned long long global, player, lists, unverified;
    bool stopped;
} SkyrimStorageActivity;
SkyrimStorageActivity skyrim_papyrusutil_storage_activity(void);
#endif
#ifdef __cplusplus
}
#endif
