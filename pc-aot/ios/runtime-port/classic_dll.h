/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stddef.h>

enum { SKYRIM_DLL_SLOTS = 4 };
typedef enum {
    SKYRIM_DLL_READY, SKYRIM_DLL_LINKED, SKYRIM_DLL_LIMIT, SKYRIM_DLL_UNSUPPORTED,
    SKYRIM_DLL_NO_MATCH, SKYRIM_DLL_CONFLICT, SKYRIM_DLL_FAILED
} SkyrimDllStatus;
typedef enum {
    SKYRIM_DLL_REASON_NONE, SKYRIM_DLL_REASON_IMPORT, SKYRIM_DLL_REASON_ENGINE,
    SKYRIM_DLL_REASON_REGISTRATION, SKYRIM_DLL_REASON_TYPE,
    SKYRIM_DLL_REASON_CALLED_IMPORT, SKYRIM_DLL_REASON_INTERFACE, SKYRIM_DLL_REASON_EXECUTION
} SkyrimDllReason;
typedef struct {
    SkyrimDllStatus status;
    SkyrimDllReason reason;
    unsigned slot, functions, skipped, calls, errors, deferred, interface_id;
    char missing_library[128], missing_symbol[128];
} SkyrimDllReport;

/* Return the winning script from this DLL's package. The returned bytes
 * need only survive until the next callback or the end of prepare. */
typedef bool (*SkyrimDllReadScript)(void *context, const char *class_name, const void **bytes, size_t *size);

/* Startup thread only, before the game registers its Papyrus natives.
 * A failed candidate consumes no slot. */
SkyrimDllReport skyrim_classic_dll_prepare(const void *dll, size_t size, const char *basename,
                                          SkyrimDllReadScript read_script, void *context);
SkyrimDllReport skyrim_classic_dll_status(unsigned slot);
void skyrim_classic_dll_retire(void);
