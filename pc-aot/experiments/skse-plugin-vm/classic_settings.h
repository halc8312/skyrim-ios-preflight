/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef SKYRIM_CLASSIC_SETTINGS_H
#define SKYRIM_CLASSIC_SETTINGS_H
#include "classic_scalar.h"
#include "plugin_trial.h"
#include "../skse-cosave/mod_history.h"

typedef struct SkseClassicSettings SkseClassicSettings;

typedef struct { uint8_t words[8], seen; } SkseSettingsBootstrap;

/* Collect the required input bytes during the existing executable digest
 * pass. The verified digest must come from that same read stream. */
void skse_classic_settings_scan_bootstrap(SkseSettingsBootstrap *, uint64_t offset, const void *, size_t size);
bool skse_classic_settings_copy_bootstrap(const SkseSettingsBootstrap *, const uint8_t digest[32], uint8_t words[8]);

typedef enum {
    SKSE_SETTINGS_GET_INT = 1, SKSE_SETTINGS_GET_FLOAT, SKSE_SETTINGS_GET_STRING,
    SKSE_SETTINGS_SET_INT, SKSE_SETTINGS_SET_FLOAT, SKSE_SETTINGS_SET_STRING, SKSE_SETTINGS_SAVE,
    SKSE_SETTINGS_LOAD, SKSE_SETTINGS_INT_LIST_CLEAR, SKSE_SETTINGS_INT_LIST_GET,
    SKSE_SETTINGS_INT_LIST_RESIZE, SKSE_SETTINGS_INT_LIST_SET,
    SKSE_SETTINGS_HAS_INT, SKSE_SETTINGS_HAS_FLOAT, SKSE_SETTINGS_HAS_STRING,
    SKSE_SETTINGS_UNSET_INT, SKSE_SETTINGS_UNSET_FLOAT, SKSE_SETTINGS_UNSET_STRING,
    SKSE_SETTINGS_INT_LIST_COUNT, SKSE_SETTINGS_INT_LIST_HAS, SKSE_SETTINGS_INT_LIST_FIND,
    SKSE_SETTINGS_INT_LIST_ADD, SKSE_SETTINGS_INT_LIST_REMOVE, SKSE_SETTINGS_INT_LIST_REMOVE_AT,
    SKSE_SETTINGS_FLOAT_LIST_COUNT, SKSE_SETTINGS_FLOAT_LIST_GET, SKSE_SETTINGS_FLOAT_LIST_REMOVE_AT,
    SKSE_SETTINGS_STRING_LIST_COUNT, SKSE_SETTINGS_STRING_LIST_GET, SKSE_SETTINGS_STRING_LIST_HAS,
    SKSE_SETTINGS_STRING_LIST_FIND, SKSE_SETTINGS_STRING_LIST_ADD, SKSE_SETTINGS_STRING_LIST_REMOVE,
    SKSE_SETTINGS_STRING_LIST_REMOVE_AT,
    SKSE_SETTINGS_FLOAT_LIST_CLEAR, SKSE_SETTINGS_STRING_LIST_CLEAR,
    SKSE_SETTINGS_FLOAT_LIST_SET, SKSE_SETTINGS_STRING_LIST_SET,
    SKSE_SETTINGS_INT_LIST_INSERT_AT, SKSE_SETTINGS_FLOAT_LIST_INSERT_AT, SKSE_SETTINGS_STRING_LIST_INSERT_AT,
    SKSE_SETTINGS_FLOAT_LIST_ADD, SKSE_SETTINGS_FLOAT_LIST_HAS, SKSE_SETTINGS_FLOAT_LIST_FIND,
    SKSE_SETTINGS_FLOAT_LIST_REMOVE, SKSE_SETTINGS_METHOD_LIMIT
} SkseSettingsMethod;

typedef enum {
    SKSE_SETTINGS_OK, SKSE_SETTINGS_ARGUMENT, SKSE_SETTINGS_VERSION,
    SKSE_SETTINGS_MEMORY, SKSE_SETTINGS_STARTUP, SKSE_SETTINGS_SIGNATURE,
    SKSE_SETTINGS_RETIRED, SKSE_SETTINGS_EXECUTION, SKSE_SETTINGS_STORAGE,
    SKSE_SETTINGS_PUBLISHED_UNSYNCED
} SkseSettingsStatus;

typedef struct {
    const uint8_t *dll, *pex;
    size_t dll_size, pex_size;
    int game_fd, settings_fd;
    uint8_t profile[16];
    /* The host extracts these two words from its verified LE executable. */
    uint8_t bootstrap[8];
    uint64_t epoch;
    uint32_t uptime_ms;
} SkseSettingsInputs;

/* One serialized owner for the lifetime of the settings scope. The selected
 * game view is read-only. The app-owned private directory and the game
 * descriptor are duplicated. Byte inputs are borrowed only for open. */
SkseSettingsStatus skse_classic_settings_open(const SkseSettingsInputs *, SkseClassicSettings **);
void skse_classic_settings_close(SkseClassicSettings *);

/* Optional, before publication. The host attests that the effective
 * PapyrusUtil.pex belongs to this DLL's package. Bytes are borrowed only
 * for digest and static native signature verification. */
typedef enum {
    SKSE_UTIL_GET_VERSION, SKSE_UTIL_CLAMP_INT, SKSE_UTIL_CLAMP_FLOAT, SKSE_UTIL_WRAP_INT, SKSE_UTIL_WRAP_FLOAT,
    SKSE_UTIL_SIGN_INT, SKSE_UTIL_SIGN_FLOAT, SKSE_UTIL_METHOD_LIMIT
} SkseUtilMethod;
SkseSettingsStatus skse_classic_settings_enable_util(SkseClassicSettings *, uint64_t epoch,
    const uint8_t *pex, size_t size);
bool skse_classic_settings_has_util(const SkseClassicSettings *, uint64_t epoch);
SkseSettingsStatus skse_classic_settings_invoke_util(SkseClassicSettings *, uint64_t epoch, SkseUtilMethod,
    const SkseClassicScalar *, size_t count, uint32_t uptime_ms, SkseClassicScalarResult *, uint64_t *ticket,
    SkseX86Result *);

/* Optional launch preparation of a selected file using GetIntValue. The
 * preparation budget is larger than the gameplay budget. It cannot write. */
SkseSettingsStatus skse_classic_settings_prepare(SkseClassicSettings *, uint64_t epoch,
    const SkseClassicScalar arguments[3], uint32_t uptime_ms, SkseClassicScalarResult *, SkseX86Result *);

/* One pending call at a time. The result and ticket are assigned only on
 * success. Commit the ticket while the original receiver is still valid.
 * Discard retires the scope because the DLL may have changed its own state. */
SkseSettingsStatus skse_classic_settings_invoke(SkseClassicSettings *, uint64_t epoch, SkseSettingsMethod,
    const SkseClassicScalar *, size_t count, uint32_t uptime_ms, SkseClassicScalarResult *, uint64_t *ticket,
    SkseX86Result *);
SkseSettingsStatus skse_classic_settings_commit(SkseClassicSettings *, uint64_t epoch, uint64_t ticket);
void skse_classic_settings_discard(SkseClassicSettings *, uint64_t epoch, uint64_t ticket);

/* The same rows describe the DLL declarations and the game's native
 * functions. Every row starts with Form, String. The remaining columns
 * give result type, arity and up to two scalar arguments. No VM array or
 * object-valued element crosses this boundary. */
#define SKSE_STORAGE_TYPED_LIST(X, ID, NAME, T) \
    X(SKSE_GLOBAL_##ID##_LIST_ADD,         NAME "ListAdd",        3, 4, T, 5) \
    X(SKSE_GLOBAL_##ID##_LIST_COUNT,       NAME "ListCount",      3, 2, 0, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_GET,         NAME "ListGet",        T, 3, 3, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_SET,         NAME "ListSet",        T, 4, 3, T) \
    X(SKSE_GLOBAL_##ID##_LIST_CLEAR,       NAME "ListClear",      3, 2, 0, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_HAS,         NAME "ListHas",        5, 3, T, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_FIND,        NAME "ListFind",       3, 3, T, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_COUNT_VALUE, NAME "ListCountValue", 3, 4, T, 5) \
    X(SKSE_GLOBAL_##ID##_LIST_REMOVE,      NAME "ListRemove",     3, 4, T, 5) \
    X(SKSE_GLOBAL_##ID##_LIST_REMOVE_AT,   NAME "ListRemoveAt",   5, 3, 3, 0) \
    X(SKSE_GLOBAL_##ID##_LIST_INSERT,      NAME "ListInsert",     5, 4, 3, T) \
    X(SKSE_GLOBAL_##ID##_LIST_PLUCK,       NAME "ListPluck",      T, 4, 3, T) \
    X(SKSE_GLOBAL_##ID##_LIST_RESIZE,      NAME "ListResize",     3, 4, 3, T)

#define SKSE_STORAGE_EXTRA_ROWS(X) \
    X(SKSE_GLOBAL_PLUCK_INT,    "PluckIntValue",    3, 3, 3, 0) \
    X(SKSE_GLOBAL_PLUCK_FLOAT,  "PluckFloatValue",  4, 3, 4, 0) \
    X(SKSE_GLOBAL_PLUCK_STRING, "PluckStringValue", 2, 3, 2, 0) \
    X(SKSE_GLOBAL_ADJUST_INT,   "AdjustIntValue",   3, 3, 3, 0) \
    X(SKSE_GLOBAL_ADJUST_FLOAT, "AdjustFloatValue", 4, 3, 4, 0) \
    SKSE_STORAGE_TYPED_LIST(X, INT,    "Int",    3) \
    X(SKSE_GLOBAL_INT_LIST_ADJUST, "IntListAdjust", 3, 4, 3, 3) \
    SKSE_STORAGE_TYPED_LIST(X, FLOAT,  "Float",  4) \
    X(SKSE_GLOBAL_FLOAT_LIST_ADJUST, "FloatListAdjust", 4, 4, 3, 4) \
    SKSE_STORAGE_TYPED_LIST(X, STRING, "String", 2)

typedef enum {
    SKSE_GLOBAL_GET_INT, SKSE_GLOBAL_SET_INT, SKSE_GLOBAL_HAS_INT, SKSE_GLOBAL_UNSET_INT,
    SKSE_GLOBAL_GET_FLOAT, SKSE_GLOBAL_SET_FLOAT, SKSE_GLOBAL_HAS_FLOAT, SKSE_GLOBAL_UNSET_FLOAT,
    SKSE_GLOBAL_GET_STRING, SKSE_GLOBAL_SET_STRING, SKSE_GLOBAL_HAS_STRING, SKSE_GLOBAL_UNSET_STRING,
#define SKSE_STORAGE_ID(ID, name, result, count, a, b) ID,
    SKSE_STORAGE_EXTRA_ROWS(SKSE_STORAGE_ID)
#undef SKSE_STORAGE_ID
    SKSE_GLOBAL_METHOD_LIMIT
} SkseStorageGlobalMethod;

enum { SKSE_STORAGE_LIST_RESIZE_MAX = 128 };

/* Before publication, verify the effective StorageUtil.pex from the DLL's
 * package. The bytes are borrowed only during verification. No Keyword
 * owner is required for global values in the current world's records. */
SkseSettingsStatus skse_classic_storage_enable_globals(SkseClassicSettings *, uint64_t epoch,
    const uint8_t *pex, size_t size);
bool skse_classic_storage_has_globals(const SkseClassicSettings *, uint64_t epoch);
/* Argument zero must be SKSE_CLASSIC_CATALOG_FORM with an empty payload
 * (Papyrus None). Use the same commit and discard calls as JsonUtil. */
SkseSettingsStatus skse_classic_storage_invoke_global(SkseClassicSettings *, uint64_t epoch,
    SkseStorageGlobalMethod, const SkseClassicScalar *, size_t count, uint32_t uptime_ms,
    SkseClassicScalarResult *, uint64_t *ticket, SkseX86Result *);
/* The caller independently verifies the live Character reference for this
 * call. Its copied, non-dynamic FormID and type (0x3e) use the isolated
 * handle 0xffff00000000 | FormID. Argument zero still has an empty payload.
 * The identity grants no authority to resolve a form during a later load. */
SkseSettingsStatus skse_classic_storage_invoke_actor(SkseClassicSettings *, uint64_t epoch,
    SkseStorageGlobalMethod, const SkseClassicFormSnapshot *, const SkseClassicScalar *, size_t count,
    uint32_t uptime_ms, SkseClassicScalarResult *, uint64_t *ticket, SkseX86Result *);

typedef enum {
    SKSE_STORAGE_KEYWORD_GET_INT = SKSE_GLOBAL_GET_INT, SKSE_STORAGE_KEYWORD_SET_INT = SKSE_GLOBAL_SET_INT,
    SKSE_STORAGE_KEYWORD_METHOD_LIMIT
} SkseStorageKeywordMethod;

/* Opt in for the verified Wearable Lanterns static Keyword for this scope.
 * The caller attests the current loaded owner and the original local Keyword.
 * The exact StorageUtil.pex bytes and the owner's name are borrowed only for
 * this call. An already enabled scope cannot change its owner index. */
SkseSettingsStatus skse_classic_storage_enable_keyword(SkseClassicSettings *, uint64_t epoch,
    const uint8_t *storage_pex, size_t pex_size, const SkseLoadedMod *owner);
/* The caller verifies the live Keyword and copies only its identity. The key
 * length includes NUL. int_bits is the GET default or SET value. Use the
 * same commit and discard calls as JsonUtil; neither native can write files. */
SkseSettingsStatus skse_classic_storage_invoke_keyword(SkseClassicSettings *, uint64_t epoch,
    SkseStorageKeywordMethod, const SkseClassicFormSnapshot *, const char *key, size_t key_size,
    uint32_t int_bits, uint32_t uptime_ms, SkseClassicScalarResult *, uint64_t *ticket, SkseX86Result *);

/* Exact PapyrusUtil 3.3 record callbacks in the same isolated session as its
 * natives. The owner serializes calls and supplies the current, frozen
 * Classic catalog for the verified game save or load. The callback sees
 * independent copies of the names and indices. */
SkseSettingsStatus skse_classic_storage_capture(SkseClassicSettings *, uint64_t epoch,
    const SkseLoadedMod *, size_t count, uint32_t uptime_ms, SksePluginRecordSet **out);
enum { SKSE_CLASSIC_STORAGE_UID = 0x424510a2 };
/* Reset the previous world's records after a verified load without a match. */
SkseSettingsStatus skse_classic_storage_reset(SkseClassicSettings *, uint64_t epoch,
    const SkseLoadedMod *, size_t count, uint32_t uptime_ms);
SkseSettingsStatus skse_classic_storage_restore(SkseClassicSettings *, uint64_t epoch,
    const SkseLoadedMod *, size_t count, uint32_t uptime_ms,
    const SksePluginRecordSet *, const SkseSerialResolvers *);
/* Supply only actors independently verified in the current world for this
 * load. IDs use the current mod order. Snapshots are borrowed for this call
 * only. Unlisted lookups fail. The bound includes the optional Keyword. */
SkseSettingsStatus skse_classic_storage_restore_actors(SkseClassicSettings *, uint64_t epoch,
    const SkseLoadedMod *, size_t count, uint32_t uptime_ms,
    const SksePluginRecordSet *, const SkseSerialResolvers *,
    const SkseClassicFormSnapshot *actors, size_t actor_count);
#endif
