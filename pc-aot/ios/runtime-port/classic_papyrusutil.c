/* SPDX-License-Identifier: GPL-3.0-only */
#include "x86.h"
#include "classic_papyrusutil.h"
#include "classic_papyrus_status.h"
#include "classic_vm_epoch.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { STORAGE_GET = SKYRIM_PAPYRUSUTIL_FUNCTIONS + 1, STORAGE_SET,
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
       UTIL_FIRST = STORAGE_GET + SKSE_GLOBAL_METHOD_LIMIT
#else
       UTIL_FIRST
#endif
};

/* Types: 2 string, 3 int, 4 float, 5 bool (classic_settings signatures). */
static const ClassicValueFunction functions[] = {
    {"JsonUtil", "GetIntValue", 1, 3, 3, {2, 2, 3}},
    {"JsonUtil", "GetFloatValue", 2, 4, 3, {2, 2, 4}},
    {"JsonUtil", "GetStringValue", 3, 2, 3, {2, 2, 2}},
    {"JsonUtil", "SetIntValue", 4, 3, 3, {2, 2, 3}},
    {"JsonUtil", "SetFloatValue", 5, 4, 3, {2, 2, 4}},
    {"JsonUtil", "SetStringValue", 6, 2, 3, {2, 2, 2}},
    {"JsonUtil", "Save", 7, 5, 2, {2, 5}},
    {"JsonUtil", "Load", 8, 5, 1, {2}},
    {"JsonUtil", "IntListClear", 9, 3, 2, {2, 2}},
    {"JsonUtil", "IntListGet", 10, 3, 3, {2, 2, 3}},
    {"JsonUtil", "IntListResize", 11, 3, 4, {2, 2, 3, 3}},
    {"JsonUtil", "IntListSet", 12, 3, 4, {2, 2, 3, 3}},
    {"JsonUtil", "HasIntValue", 13, 5, 2, {2, 2}},
    {"JsonUtil", "HasFloatValue", 14, 5, 2, {2, 2}},
    {"JsonUtil", "HasStringValue", 15, 5, 2, {2, 2}},
    {"JsonUtil", "UnsetIntValue", 16, 5, 2, {2, 2}},
    {"JsonUtil", "UnsetFloatValue", 17, 5, 2, {2, 2}},
    {"JsonUtil", "UnsetStringValue", 18, 5, 2, {2, 2}},
    {"JsonUtil", "IntListCount", 19, 3, 2, {2, 2}},
    {"JsonUtil", "IntListHas", 20, 5, 3, {2, 2, 3}},
    {"JsonUtil", "IntListFind", 21, 3, 3, {2, 2, 3}},
    {"JsonUtil", "IntListAdd", 22, 3, 4, {2, 2, 3, 5}},
    {"JsonUtil", "IntListRemove", 23, 3, 4, {2, 2, 3, 5}},
    {"JsonUtil", "IntListRemoveAt", 24, 5, 3, {2, 2, 3}},
    {"JsonUtil", "FloatListCount", 25, 3, 2, {2, 2}},
    {"JsonUtil", "FloatListGet", 26, 4, 3, {2, 2, 3}},
    {"JsonUtil", "FloatListRemoveAt", 27, 5, 3, {2, 2, 3}},
    {"JsonUtil", "StringListCount", 28, 3, 2, {2, 2}},
    {"JsonUtil", "StringListGet", 29, 2, 3, {2, 2, 3}},
    {"JsonUtil", "StringListHas", 30, 5, 3, {2, 2, 2}},
    {"JsonUtil", "StringListFind", 31, 3, 3, {2, 2, 2}},
    {"JsonUtil", "StringListAdd", 32, 3, 4, {2, 2, 2, 5}},
    {"JsonUtil", "StringListRemove", 33, 3, 4, {2, 2, 2, 5}},
    {"JsonUtil", "StringListRemoveAt", 34, 5, 3, {2, 2, 3}},
    {"JsonUtil", "FloatListClear", 35, 3, 2, {2, 2}},
    {"JsonUtil", "StringListClear", 36, 3, 2, {2, 2}},
    {"JsonUtil", "FloatListSet", 37, 4, 4, {2, 2, 3, 4}},
    {"JsonUtil", "StringListSet", 38, 2, 4, {2, 2, 3, 2}},
    {"JsonUtil", "IntListInsertAt", 39, 5, 4, {2, 2, 3, 3}},
    {"JsonUtil", "FloatListInsertAt", 40, 5, 4, {2, 2, 3, 4}},
    {"JsonUtil", "StringListInsertAt", 41, 5, 4, {2, 2, 3, 2}},
    {"JsonUtil", "FloatListAdd", 42, 3, 4, {2, 2, 4, 5}},
    {"JsonUtil", "FloatListHas", 43, 5, 3, {2, 2, 4}},
    {"JsonUtil", "FloatListFind", 44, 3, 3, {2, 2, 4}},
    {"JsonUtil", "FloatListRemove", 45, 3, 4, {2, 2, 4, 5}},
    {"StorageUtil", "GetIntValue", STORAGE_GET, 3, 3, {CLASSIC_VALUES_FORM, 2, 3}},
    {"StorageUtil", "SetIntValue", STORAGE_SET, 3, 3, {CLASSIC_VALUES_FORM, 2, 3}},
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    {"StorageUtil", "HasIntValue", STORAGE_GET + SKSE_GLOBAL_HAS_INT, 5, 2, {CLASSIC_VALUES_FORM, 2}},
    {"StorageUtil", "UnsetIntValue", STORAGE_GET + SKSE_GLOBAL_UNSET_INT, 5, 2, {CLASSIC_VALUES_FORM, 2}},
    {"StorageUtil", "GetFloatValue", STORAGE_GET + SKSE_GLOBAL_GET_FLOAT, 4, 3, {CLASSIC_VALUES_FORM, 2, 4}},
    {"StorageUtil", "SetFloatValue", STORAGE_GET + SKSE_GLOBAL_SET_FLOAT, 4, 3, {CLASSIC_VALUES_FORM, 2, 4}},
    {"StorageUtil", "HasFloatValue", STORAGE_GET + SKSE_GLOBAL_HAS_FLOAT, 5, 2, {CLASSIC_VALUES_FORM, 2}},
    {"StorageUtil", "UnsetFloatValue", STORAGE_GET + SKSE_GLOBAL_UNSET_FLOAT, 5, 2, {CLASSIC_VALUES_FORM, 2}},
    {"StorageUtil", "GetStringValue", STORAGE_GET + SKSE_GLOBAL_GET_STRING, 2, 3, {CLASSIC_VALUES_FORM, 2, 2}},
    {"StorageUtil", "SetStringValue", STORAGE_GET + SKSE_GLOBAL_SET_STRING, 2, 3, {CLASSIC_VALUES_FORM, 2, 2}},
    {"StorageUtil", "HasStringValue", STORAGE_GET + SKSE_GLOBAL_HAS_STRING, 5, 2, {CLASSIC_VALUES_FORM, 2}},
    {"StorageUtil", "UnsetStringValue", STORAGE_GET + SKSE_GLOBAL_UNSET_STRING, 5, 2, {CLASSIC_VALUES_FORM, 2}},
#define SKSE_STORAGE_NATIVE(ID, name, result, count, a, b) \
    {"StorageUtil", name, STORAGE_GET + ID, result, count, {CLASSIC_VALUES_FORM, 2, a, b}},
    SKSE_STORAGE_EXTRA_ROWS(SKSE_STORAGE_NATIVE)
#undef SKSE_STORAGE_NATIVE
    {"PapyrusUtil", "GetVersion", UTIL_FIRST + SKSE_UTIL_GET_VERSION, 3, 0, {0}},
    {"PapyrusUtil", "ClampInt", UTIL_FIRST + SKSE_UTIL_CLAMP_INT, 3, 3, {3, 3, 3}},
    {"PapyrusUtil", "ClampFloat", UTIL_FIRST + SKSE_UTIL_CLAMP_FLOAT, 4, 3, {4, 4, 4}},
    {"PapyrusUtil", "WrapInt", UTIL_FIRST + SKSE_UTIL_WRAP_INT, 3, 3, {3, 3, 3}},
    {"PapyrusUtil", "WrapFloat", UTIL_FIRST + SKSE_UTIL_WRAP_FLOAT, 4, 3, {4, 4, 4}},
    {"PapyrusUtil", "SignInt", UTIL_FIRST + SKSE_UTIL_SIGN_INT, 3, 2, {5, 3}},
    {"PapyrusUtil", "SignFloat", UTIL_FIRST + SKSE_UTIL_SIGN_FLOAT, 4, 2, {5, 4}},
#endif
};
enum { ALL_FUNCTIONS = sizeof functions / sizeof functions[0] };
_Static_assert((unsigned)ALL_FUNCTIONS <= CLASSIC_VALUES_DEFAULT_FUNCTIONS, "default provider capacity");
static ClassicValueFunction selected[ALL_FUNCTIONS];
static atomic_ullong published, calls, refused_stale, commits, discards, errors;

static bool contains_method(const ClassicValueFunction *table, size_t count,
                            const char *script, const char *name, int arity) {
    if (!script || !name) return false;
    for (size_t i = 0; i < count; ++i) {
        const ClassicValueFunction *row = &table[i];
        if ((arity < 0 || row->count == (unsigned)arity) &&
            !strcasecmp(row->class_name, script) && !strcasecmp(row->name, name))
            return true;
    }
    return false;
}

bool skyrim_papyrusutil_models_method(const char *script, const char *name, unsigned arity) {
    return arity <= CLASSIC_VALUES_ARGS && contains_method(functions, ALL_FUNCTIONS, script, name, (int)arity);
}

bool skyrim_papyrusutil_models_name(const char *script, const char *name) {
    return contains_method(functions, ALL_FUNCTIONS, script, name, -1);
}

bool skyrim_papyrusutil_requested_method(const char *script, const char *name, unsigned arity) {
    return arity <= CLASSIC_VALUES_ARGS && contains_method(selected,
        (size_t)atomic_load_explicit(&published, memory_order_acquire), script, name, (int)arity);
}

static SkyrimPapyrusUtilBackend backend;
static bool util_enabled;
static unsigned settings_count;
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
_Static_assert(SKSE_GLOBAL_GET_INT == 0 && SKSE_GLOBAL_SET_INT == 1 &&
               UTIL_FIRST - 1 + SKSE_UTIL_METHOD_LIMIT == ALL_FUNCTIONS, "settings method ranges");
static bool settings_has_util(const SkyrimPapyrusUtilBackend *);
static bool settings_has_globals(const SkyrimPapyrusUtilBackend *);
static uint64_t provider_epoch;
static atomic_uint_fast64_t awaiting_storage_world;
static atomic_ullong storage_committed[2][2], storage_unverified;
static atomic_bool storage_stopped;

/* Only the serialized provider can query the DLL session. Expose a sticky
 * fault bit to the UI without giving it access to the backend lifetime. */
static void check_storage_after_failure(void) {
    if (settings_count == UTIL_FIRST - 1 && !settings_has_globals(&backend))
        atomic_store_explicit(&storage_stopped, true, memory_order_relaxed);
}

SkyrimStorageActivity skyrim_papyrusutil_storage_activity(void) {
    const unsigned long long global_lists = atomic_load_explicit(&storage_committed[0][1], memory_order_relaxed);
    const unsigned long long player_lists = atomic_load_explicit(&storage_committed[1][1], memory_order_relaxed);
    return (SkyrimStorageActivity){
        .global = global_lists + atomic_load_explicit(&storage_committed[0][0], memory_order_relaxed),
        .player = player_lists + atomic_load_explicit(&storage_committed[1][0], memory_order_relaxed),
        .lists = global_lists + player_lists,
        .unverified = atomic_load_explicit(&storage_unverified, memory_order_relaxed),
        .stopped = atomic_load_explicit(&storage_stopped, memory_order_relaxed)
    };
}

/* A load can fail before the observer obtains a ticket. Only the initial
 * world is known clean without an authenticated restore or reset. */
void skyrim_papyrusutil_expect_storage(const SkyrimVmScope *scope) {
    uint_fast64_t seen = atomic_load(&awaiting_storage_world);
    while (seen < scope->epoch && !atomic_compare_exchange_weak(&awaiting_storage_world, &seen, scope->epoch)) {}
}

static bool storage_ready(const SkyrimPapyrusUtilSettings *settings, uint64_t epoch) {
    return epoch && (settings->storage_world == epoch ||
                     (epoch == 1 && !atomic_load(&awaiting_storage_world)));
}
static atomic_uint lantern_reports;

void skyrim_papyrusutil_report_lantern(enum SkyrimLanternDiagnostic phase, bool accepted) {
    const unsigned bit = 1u << ((unsigned)phase * 2u + (unsigned)accepted);
    if (atomic_fetch_or_explicit(&lantern_reports, bit, memory_order_relaxed) & bit) return;
    const int saved_errno = errno;
    fprintf(stderr, "IOS_CLASSIC_LANTERN schema=1 phase=%u accepted=%u\n", (unsigned)phase, (unsigned)accepted);
    errno = saved_errno;
}
#endif

/* One call at a time: the staged Run holds its busy flag for the whole call,
 * so this state needs no lock. A revert on another thread only changes the
 * generation; the call notices at its next check. */
static struct {
    bool active, ticketed, committing;
    SkyrimVmScope scope;
    ClassicValueFrame frame;
    const CPU *owner;
    uint64_t ticket;
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    enum SkyrimLanternDiagnostic lantern;
    atomic_ullong *storage_counter;
#endif
} call;

static bool still_current(void) {
    SkyrimVmScope now;
    return skyrim_vm_scope_current(&now) && now.epoch == call.scope.epoch && now.registry == call.scope.registry;
}

static bool read_guest(void *context, CPU *c, uint32_t address, void *bytes, size_t length) {
    (void)context;
    return backend.read_guest(backend.context, c, address, bytes, length);
}

static bool copy_string(void *context, CPU *c, uint32_t address, char *text, size_t capacity) {
    (void)context;
    return backend.copy_string(backend.context, c, address, text, capacity);
}

static bool copy_form_id(void *context, CPU *c, const ClassicValueFrame *frame, uint32_t address, uint32_t *identity) {
    (void)context;
    return backend.copy_form_id && call.active && c == call.owner && classic_value_same_frame(frame, &call.frame) &&
           still_current() && backend.copy_form_id(backend.context, c, frame, address, identity);
}

static bool owns_frame(void *context, CPU *c, uint64_t epoch, const ClassicValueFrame *frame) {
    (void)context; (void)epoch;
    if (!c || !frame) return false;
    if (!call.active) {
        /* The first check of a Run: the VM must be open, and this generation is the call's. */
        if (!skyrim_vm_scope_current(&call.scope) || call.scope.registry != frame->registry) {
            atomic_fetch_add_explicit(&refused_stale, 1, memory_order_relaxed);
            return false;
        }
        call.active = true;
        call.frame = *frame;
        call.owner = c;
        return true;
    }
    if (c != call.owner || !classic_value_same_frame(&call.frame, frame)) return false;
    if (still_current()) return true;
    atomic_fetch_add_explicit(&refused_stale, 1, memory_order_relaxed);
    return false;
}

static bool invoke(void *context, uint64_t epoch, uint32_t function, const ClassicValue *args, size_t count,
                   ClassicValue *result, char *text, size_t capacity) {
    (void)context; (void)epoch;
    if (!call.active || call.ticketed || !function ||
        (function > settings_count && !(util_enabled && function >= UTIL_FIRST && function <= ALL_FUNCTIONS)))
        return false;
    atomic_fetch_add_explicit(&calls, 1, memory_order_relaxed);
    uint64_t ticket = 0;
    if (!backend.invoke(backend.context, function, args, count, result, text, capacity, &ticket)) {
        atomic_fetch_add_explicit(&errors, 1, memory_order_relaxed);
        return false;
    }
    call.ticketed = true;
    call.ticket = ticket;
    return true;
}

static bool commit(void *context, uint64_t epoch, uint32_t function) {
    (void)context; (void)epoch; (void)function;
    if (!call.active || !call.ticketed) return false;
    if (!skyrim_vm_commit_begin(&call.scope)) {
        /* Reverted since the call began: write neither the result nor the file. */
        atomic_fetch_add_explicit(&refused_stale, 1, memory_order_relaxed);
        return false;
    }
    if (!backend.commit(backend.context, call.ticket)) {
        skyrim_vm_commit_end();
        atomic_fetch_add_explicit(&errors, 1, memory_order_relaxed);
        return false;
    }
    call.ticketed = false;
    call.committing = true;  /* held until the result is written (finished) */
    atomic_fetch_add_explicit(&commits, 1, memory_order_relaxed);
    return true;
}

static void discard(void *context, uint64_t epoch) {
    (void)context; (void)epoch;
    if (!call.ticketed) return;
    backend.discard(backend.context, call.ticket);
    call.ticketed = false;
    atomic_fetch_add_explicit(&discards, 1, memory_order_relaxed);
}

static void finished(void *context, uint64_t epoch) {
    (void)context; (void)epoch;
    if (call.ticketed) discard(NULL, 0);  /* a path that never reached commit or discard */
    if (call.committing) skyrim_vm_commit_end();
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    if (call.committing && call.lantern) skyrim_papyrusutil_report_lantern(call.lantern, true);
    if (call.committing && call.storage_counter)
        atomic_fetch_add_explicit(call.storage_counter, 1, memory_order_relaxed);
    if (!call.committing) check_storage_after_failure();
#endif
    memset(&call, 0, sizeof call);
}

int skyrim_papyrusutil_publish(const SkyrimPapyrusUtilBackend *source, uint64_t values_epoch) {
    if (!source || !source->invoke || !source->commit || !source->discard || !source->read_guest
            || !source->copy_string || !values_epoch || backend.invoke) return -1;
    backend = *source;
    bool globals = false;
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    globals = settings_has_globals(source);
#endif
    settings_count = globals ? UTIL_FIRST - 1 : backend.copy_form_id ? STORAGE_SET : SKYRIM_PAPYRUSUTIL_FUNCTIONS;
    size_t count = settings_count;
    memcpy(selected, functions, count * sizeof *selected);
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    util_enabled = settings_has_util(source);
    if (util_enabled) {
        memcpy(selected + count, functions + UTIL_FIRST - 1, SKSE_UTIL_METHOD_LIMIT * sizeof *selected);
        count += SKSE_UTIL_METHOD_LIMIT;
    }
#endif
    const ClassicValueRequest request = {
        .epoch = values_epoch, .functions = selected, .count = count,
        .read_guest = read_guest, .copy_string = copy_string,
        .copy_form_id = backend.copy_form_id ? copy_form_id : NULL, .allow_none_form = globals,
        .owns_frame = owns_frame, .invoke = invoke,
        .commit = commit, .discard = discard, .finished = finished, .context = &backend
    };
    if (!skse_classic_values_request(&request)) {
        util_enabled = false;
        settings_count = 0;
        backend = (SkyrimPapyrusUtilBackend){0};
        atomic_fetch_add_explicit(&errors, 1, memory_order_relaxed);
        return -1;
    }
#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
    provider_epoch = values_epoch;
#endif
    atomic_store(&published, count);
    return 0;
}

const ClassicValueFunction *skyrim_papyrusutil_functions(void) {
    return atomic_load(&published) ? selected : functions;
}

void skyrim_papyrusutil_stats(SkyrimPapyrusUtilStats *out) {
    *out = (SkyrimPapyrusUtilStats){atomic_load(&published), atomic_load(&calls), atomic_load(&refused_stale),
                                    atomic_load(&commits), atomic_load(&discards), atomic_load(&errors)};
}

void skyrim_papyrusutil_report(void) {
    SkyrimPapyrusUtilStats s;
    skyrim_papyrusutil_stats(&s);
    fprintf(stderr, "IOS_PAPYRUSUTIL schema=1 published=%llu calls=%llu refused_stale=%llu commits=%llu "
            "discards=%llu errors=%llu\n", (unsigned long long)s.published, (unsigned long long)s.calls,
            (unsigned long long)s.refused_stale, (unsigned long long)s.commits, (unsigned long long)s.discards,
            (unsigned long long)s.errors);
}

#ifdef SKYRIM_CLASSIC_SETTINGS_BACKEND
#include "mod_plugins.h"
#include "probe_asset_file.h"
#include "rt.h"
#include <stdlib.h>

static const char wearable_owner[] = "Chesko_WearableLantern.esp";
enum { LANTERN_LOCAL_KEYWORD = 0x01d9a9, FORM_KEYWORD = 4 };
/* No live engine pointer enters the isolated DLL. Authorize this snapshot
 * only after the stock VM binds the argument, and again on each load. */
static const SkseClassicFormSnapshot player = {
    .id = 0x14, .type = 0x3e, .handle = UINT64_C(0xffff00000014)
};

static bool is_wearable_owner(const uint8_t *name, size_t length) {
    return !skse_classic_mod_name_compare(name, length, (const uint8_t *)wearable_owner, sizeof wearable_owner - 1);
}

static bool may_override_keyword(int view, const SkseLoadedMod *mod) {
    const char *name = (const char *)mod->name;
    if (!skyrim_plugin_name_valid(name)) return true;
    char path[5 + 256 + 1];
    const int path_length = snprintf(path, sizeof path, "Data/%s", name);
    if (path_length < 0 || (size_t)path_length >= sizeof path) return true;
    uint8_t *bytes = NULL;
    size_t length = 0;
    if (skse_probe_asset_read_prefix_unique(&view, path, 64 * 1024, &bytes, &length)) return true;
    SkyrimPluginHeader header;
    const int status = skyrim_plugin_parse_header(bytes, length, &header);
    free(bytes);
    if (status != SKYRIM_PLUGIN_HEADER_OK) return true;
    bool possible = false;
    const char *master = header.masters;
    for (unsigned i = 0; i < header.master_count; ++i) {
        const size_t n = strlen(master);
        if (is_wearable_owner((const uint8_t *)master, n)) { possible = true; break; }
        master += n + 1;
    }
    skyrim_plugin_header_free(&header);
    return possible;
}

static unsigned wearable_keyword_index(int view, const SkseLoadedMod *mods, size_t count) {
    if (!mods || count > SKSE_CLASSIC_MOD_LIMIT) return 0;
    size_t owner = 0;
    while (owner < count && !is_wearable_owner(mods[owner].name, mods[owner].length)) ++owner;
    if (owner == count || mods[owner].kind != SKSE_LOADED_CLASSIC) return 0;
    for (size_t i = owner + 1; i < count; ++i)
        if (may_override_keyword(view, &mods[i])) return 0;
    return mods[owner].index;
}

static bool enable_wearable_keyword(SkyrimPapyrusUtilSettings *scope, uint64_t world, unsigned index) {
    if (!index || index >= SKSE_CLASSIC_MOD_LIMIT) return false;
    const SkseLoadedMod owner = {(const uint8_t *)wearable_owner, sizeof wearable_owner - 1,
                                (uint8_t)index, SKSE_LOADED_CLASSIC};
    const uint32_t full_id = (uint32_t)index << 24 | LANTERN_LOCAL_KEYWORD;
    if ((scope->keyword_id && scope->keyword_id != full_id) ||
        skse_classic_storage_enable_keyword(scope->settings, scope->epoch, scope->storage_pex,
                                           scope->storage_pex_size, &owner) != SKSE_SETTINGS_OK) return false;
    scope->keyword_id = full_id;
    scope->keyword_world = world;
    return true;
}

static bool bind_wearable_keyword(SkyrimPapyrusUtilSettings *scope, uint64_t world,
                                  const SkseLoadedMod *mods, size_t count) {
    if (!scope->storage_pex || !world) return false;
    if (scope->keyword_world == world) return true;
    return enable_wearable_keyword(scope, world, wearable_keyword_index(scope->game_fd, mods, count));
}

static bool settings_invoke(void *context, unsigned method, const ClassicValue *args, size_t count,
                            ClassicValue *result, char *text, size_t capacity, uint64_t *ticket) {
    SkyrimPapyrusUtilSettings *scope = context;
    const bool storage = method >= STORAGE_GET && method < UTIL_FIRST;
    if (storage && (!count || args[0].type != CLASSIC_VALUES_FORM ||
                    !storage_ready(scope, call.scope.epoch))) return false;
    const bool for_player = storage && args[0].bits == player.id;
    if (storage && args[0].bits && !for_player) {
        if ((method != STORAGE_GET && method != STORAGE_SET) || count != 3 ||
            scope->keyword_world != call.scope.epoch ||
            args[0].bits != scope->keyword_id || args[1].type != CLASSIC_VALUES_STRING || !args[1].string ||
            args[2].type != CLASSIC_VALUES_INT) return false;
        const SkseClassicFormSnapshot keyword = {.id = args[0].bits, .type = FORM_KEYWORD,
            .handle = UINT64_C(0xffff00000000) | args[0].bits};
        SkseClassicScalarResult value;
        if (skse_classic_storage_invoke_keyword(scope->settings, scope->epoch,
                method == STORAGE_GET ? SKSE_STORAGE_KEYWORD_GET_INT : SKSE_STORAGE_KEYWORD_SET_INT,
                &keyword, args[1].string, strlen(args[1].string) + 1, args[2].bits, scope->uptime_ms,
                &value, ticket, NULL) != SKSE_SETTINGS_OK) return false;
        *result = (ClassicValue){.type = value.type, .bits = value.bits};
        call.lantern = method == STORAGE_GET ? SKYRIM_LANTERN_GET : SKYRIM_LANTERN_SET;
        return true;
    }
    SkseClassicScalar scalars[CLASSIC_VALUES_ARGS];
    if (count > CLASSIC_VALUES_ARGS) return false;
    for (size_t i = 0; i < count; ++i) {
        scalars[i] = (SkseClassicScalar){.type = args[i].type, .bits = args[i].bits};
        if (args[i].type == CLASSIC_VALUES_STRING) {
            scalars[i].text = args[i].string;
            scalars[i].text_size = strlen(args[i].string) + 1;
        }
    }
    SkseClassicScalarResult value;
    SkseSettingsStatus status;
    if (storage) {
        const SkseStorageGlobalMethod id = (SkseStorageGlobalMethod)(method - STORAGE_GET);
        call.storage_counter = &storage_committed[for_player][id >= SKSE_GLOBAL_INT_LIST_ADD];
        scalars[0] = (SkseClassicScalar){.type = SKSE_CLASSIC_CATALOG_FORM};
        status = for_player
            ? skse_classic_storage_invoke_actor(scope->settings, scope->epoch, id, &player, scalars, count,
                                                 scope->uptime_ms, &value, ticket, NULL)
            : skse_classic_storage_invoke_global(scope->settings, scope->epoch, id, scalars, count,
                                                  scope->uptime_ms, &value, ticket, NULL);
    } else if (method >= UTIL_FIRST) {
        SkseX86Result trace;
        status = skse_classic_settings_invoke_util(scope->settings, scope->epoch,
            (SkseUtilMethod)(method - UTIL_FIRST), scalars, count, scope->uptime_ms, &value, ticket, &trace);
        if (status != SKSE_SETTINGS_OK)
            fprintf(stderr, "IOS_PAPYRUSUTIL_CALL method=%u status=%u vm=%u instruction=%08x\n",
                    method, (unsigned)status, (unsigned)trace.status, trace.instruction_va);
    } else {
        status = skse_classic_settings_invoke(scope->settings, scope->epoch, (SkseSettingsMethod)method,
                                              scalars, count, scope->uptime_ms, &value, ticket, NULL);
    }
    if (status != SKSE_SETTINGS_OK) return false;
    *result = (ClassicValue){.type = value.type, .bits = value.type == CLASSIC_VALUES_STRING ? 0 : value.bits};
    if (value.type == CLASSIC_VALUES_STRING) {
        const size_t length = strnlen(value.text, sizeof value.text);
        if (!text || length >= capacity || length == sizeof value.text) {
            skse_classic_settings_discard(scope->settings, scope->epoch, *ticket);
            return false;
        }
        memcpy(text, value.text, length + 1);
    }
    return true;
}

static bool settings_has_util(const SkyrimPapyrusUtilBackend *source) {
    const SkyrimPapyrusUtilSettings *scope = source->context;
    return source->invoke == settings_invoke && scope && skse_classic_settings_has_util(scope->settings, scope->epoch);
}

static bool settings_has_globals(const SkyrimPapyrusUtilBackend *source) {
    const SkyrimPapyrusUtilSettings *scope = source->context;
    return source->invoke == settings_invoke && scope && skse_classic_storage_has_globals(scope->settings, scope->epoch);
}

static bool settings_commit(void *context, uint64_t ticket) {
    SkyrimPapyrusUtilSettings *scope = context;
    return skse_classic_settings_commit(scope->settings, scope->epoch, ticket) == SKSE_SETTINGS_OK;
}

static void settings_discard(void *context, uint64_t ticket) {
    SkyrimPapyrusUtilSettings *scope = context;
    skse_classic_settings_discard(scope->settings, scope->epoch, ticket);
}

#include "classic_guest_values.h"

static bool settings_copy_form(void *context, CPU *c, const ClassicValueFrame *frame, uint32_t address,
                               uint32_t *identity) {
    SkyrimPapyrusUtilSettings *scope = context;
    if (!still_current() || !storage_ready(scope, call.scope.epoch)) return false;
    if (settings_count == UTIL_FIRST - 1 && skse_classic_values_matches_player(c, frame, address)) {
        *identity = player.id;
        return true;
    }
    if (scope->keyword_world == call.scope.epoch && scope->keyword_id &&
        skse_classic_values_matches_static_form(c, frame, address, scope->keyword_id)) {
        *identity = scope->keyword_id;
        return true;
    }
    if (still_current()) atomic_fetch_add_explicit(&storage_unverified, 1, memory_order_relaxed);
    return false;
}

void skyrim_papyrusutil_settings_backend(SkyrimPapyrusUtilSettings *scope, SkyrimPapyrusUtilBackend *out) {
    const bool storage = scope->storage_pex || skse_classic_storage_has_globals(scope->settings, scope->epoch);
    *out = (SkyrimPapyrusUtilBackend){settings_invoke, settings_commit, settings_discard, classic_guest_read,
                                      classic_guest_copy_string, scope, storage ? settings_copy_form : NULL};
}

typedef struct {
    SkyrimVmScope expected;
    const SkseLoadedMod *mods;
    size_t count;
    SksePluginRecordSet **out;
} StorageCapture;

static bool current_capture(const StorageCapture *capture) {
    SkyrimVmScope current;
    return skyrim_vm_scope_current(&current) && current.epoch == capture->expected.epoch &&
           current.registry == capture->expected.registry;
}

unsigned skyrim_papyrusutil_storage_count(void) {
    if (!atomic_load(&published) || backend.copy_form_id != settings_copy_form) return 0;
    return settings_count - SKYRIM_PAPYRUSUTIL_FUNCTIONS;
}

bool skyrim_papyrusutil_needs_initial_catalog(void) {
    return skyrim_papyrusutil_storage_count() && ((SkyrimPapyrusUtilSettings *)backend.context)->storage_pex;
}

static bool bind_initial_catalog(void *context) {
    const StorageCapture *capture = context;
    if (!current_capture(capture)) return false;
    return bind_wearable_keyword(backend.context, capture->expected.epoch, capture->mods, capture->count) &&
           current_capture(capture);
}

bool skyrim_papyrusutil_initial_catalog(const SkyrimVmScope *scope, const SkseLoadedMod *mods, size_t count) {
    if (!scope || scope->epoch != 1 || !skyrim_papyrusutil_needs_initial_catalog()) return false;
    StorageCapture capture = {*scope, mods, count, NULL};
    const bool bound = skse_classic_values_with_provider(provider_epoch, scope->registry, bind_initial_catalog, &capture);
    skyrim_papyrusutil_report_lantern(SKYRIM_LANTERN_CATALOG, bound);
    return bound;
}

static bool capture_storage(void *context) {
    StorageCapture *capture = context;
    if (!current_capture(capture)) return false;
    SkyrimPapyrusUtilSettings *scope = backend.context;
    /* Capturing before the new VM has completed an authenticated restore
     * would copy the previous world's values into a new generation. */
    if (!storage_ready(scope, capture->expected.epoch)) return false;
    const bool had_keyword = scope->keyword_id != 0;
    const bool bound = bind_wearable_keyword(scope, capture->expected.epoch, capture->mods, capture->count);
    if (!bound && had_keyword) return false;
    uint32_t uptime;
    if (!classic_uptime(&uptime)) return false;
    SksePluginRecordSet *records = NULL;
    if (skse_classic_storage_capture(scope->settings, scope->epoch, capture->mods, capture->count,
                                     uptime, &records) != SKSE_SETTINGS_OK) {
        check_storage_after_failure();
        return false;
    }
    if (!current_capture(capture)) {
        skse_plugin_record_set_close(records);
        return false;
    }
    *capture->out = records;
    return true;
}

bool skyrim_papyrusutil_capture_storage(const SkyrimVmScope *scope, const SkseLoadedMod *mods,
                                       size_t count, SksePluginRecordSet **out) {
    if (!scope || !out || *out || !skyrim_papyrusutil_storage_count()) return false;
    StorageCapture capture = {*scope, mods, count, out};
    return skse_classic_values_with_provider(provider_epoch, scope->registry, capture_storage, &capture);
}

typedef struct {
    SkyrimVmScope vm;
    const SkseLoadedMod *mods;
    size_t count;
    const SksePluginRecordSet *records;
    const SkseSerialResolvers *resolvers;
} StorageLoad;

static bool apply_storage(void *context) {
    const StorageLoad *load = context;
    uint32_t uptime;
    SkyrimPapyrusUtilSettings *scope = backend.context;
    const bool had_keyword = scope->keyword_id != 0;
    const bool bound = bind_wearable_keyword(scope, load->vm.epoch, load->mods, load->count);
    /* Resolve only on the loading CPU, outside the epoch lock. An absent
     * player grant still permits records that need no actor lookup. */
    const bool grant_player = load->records && settings_count == UTIL_FIRST - 1 &&
        skse_classic_values_verify_player(rt_current_cpu(), load->vm.registry);
    if ((!bound && had_keyword) || !classic_uptime(&uptime) || !skyrim_vm_commit_begin(&load->vm)) return false;
    SkseSettingsStatus status = load->records ?
        skse_classic_storage_restore_actors(scope->settings, scope->epoch, load->mods, load->count,
            uptime, load->records, load->resolvers, grant_player ? &player : NULL, grant_player ? 1 : 0) :
        skse_classic_storage_reset(scope->settings, scope->epoch, load->mods, load->count, uptime);
    if (status == SKSE_SETTINGS_OK) scope->storage_world = load->vm.epoch;
    else check_storage_after_failure();
    skyrim_vm_commit_end();
    return status == SKSE_SETTINGS_OK;
}

bool skyrim_papyrusutil_apply_storage(const SkyrimVmScope *scope, const SkseLoadedMod *mods, size_t count,
                                     const SksePluginRecordSet *records, const SkseSerialResolvers *resolvers) {
    if (!scope || (records && !resolvers) || !skyrim_papyrusutil_storage_count()) return false;
    StorageLoad load = {*scope, mods, count, records, resolvers};
    return skse_classic_values_with_provider(provider_epoch, scope->registry, apply_storage, &load);
}
#endif
