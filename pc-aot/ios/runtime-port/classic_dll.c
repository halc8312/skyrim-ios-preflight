/* SPDX-License-Identifier: GPL-3.0-only */
#include "x86.h"
#include "classic_dll.h"
#include "classic_guest_values.h"
#include "classic_papyrus_values.h"
#include "classic_vm_epoch.h"
#include "classic_resident.h"
#include "classic_pex.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

_Static_assert(CLASSIC_VALUE_PROVIDER_COUNT - CLASSIC_VALUE_PROVIDER_DLL_FIRST == SKYRIM_DLL_SLOTS,
               "provider range must match the DLL slots");

/* Startup owns staging. The value dispatcher serializes Run and retirement.
 * UI readers only access immutable metadata and the atomic counters. */
typedef struct {
    const CPU *owner;
    ClassicValueFrame frame;
    SkyrimVmScope scope;
    uint64_t ticket;
    bool committing;
} DllCall;

typedef struct {
    SkseClassicResident *session;
    SkyrimDllReport metadata;
    atomic_bool published, failed;
    atomic_uint calls, errors;
    /* Written before failed becomes true and immutable thereafter. */
    uint32_t stopped_service;
    SkyrimDllReason fault;
    DllCall call;
} DllSlot;
static DllSlot slots[SKYRIM_DLL_SLOTS];

static bool report_stop(SkyrimDllReport *r, uint32_t token) {
    const char *library, *symbol;
    if (!skse_classic_resident_stop(token, &library, &symbol)) return false;
    r->reason = SKYRIM_DLL_REASON_CALLED_IMPORT;
    snprintf(r->missing_library, sizeof r->missing_library, "%s", library);
    snprintf(r->missing_symbol, sizeof r->missing_symbol, "%s", symbol);
    return true;
}

static bool owns_frame(void *ctx, CPU *cpu, uint64_t receipt, const ClassicValueFrame *frame) {
    DllSlot *s = ctx;
    SkyrimVmScope now;
    if (receipt != 1 || !cpu || !frame || atomic_load(&s->failed) ||
        !skyrim_vm_scope_current(&now) || now.registry != frame->registry) return false;
    if (!s->call.owner) s->call = (DllCall){.owner = cpu, .frame = *frame, .scope = now};
    return cpu == s->call.owner && now.epoch == s->call.scope.epoch &&
           classic_value_same_frame(frame, &s->call.frame);
}

static bool invoke(void *ctx, uint64_t receipt, uint32_t id, const ClassicValue *args, size_t count,
                   ClassicValue *out, char *text, size_t capacity) {
    DllSlot *s = ctx;
    uint32_t uptime;
    if (receipt != 1 || !id || !s->call.owner || s->call.ticket ||
        count > CLASSIC_VALUES_ARGS || !classic_uptime(&uptime)) return false;
    SkseClassicScalar input[CLASSIC_VALUES_ARGS] = {0};
    for (size_t i = 0; i < count; ++i) {
        input[i].type = args[i].type;
        if (args[i].type == CLASSIC_VALUES_STRING) {
            input[i].text = args[i].string; /* bounded copy made by the dispatcher */
            input[i].text_size = strlen(input[i].text) + 1;
        } else input[i].bits = args[i].bits;
    }
    SkseClassicScalarResult result;
    SkseX86Result trace;
    const uint64_t epoch = s->call.scope.epoch;
    if (skse_classic_resident_reset(s->session, epoch, uptime) != SKSE_RESIDENT_OK) {
        s->fault = SKYRIM_DLL_REASON_REGISTRATION;
        atomic_store(&s->failed, true);
        return false;
    }
    if (skse_classic_resident_invoke(s->session, epoch, id - 1, input, count, uptime,
                                     &result, &s->call.ticket, &trace) != SKSE_RESIDENT_OK) {
        s->fault = trace.protection_address ? SKYRIM_DLL_REASON_ENGINE : SKYRIM_DLL_REASON_EXECUTION;
        s->stopped_service = trace.failed_service;
        atomic_store(&s->failed, true);
        return false;
    }
    *out = (ClassicValue){.type = result.type, .bits = result.bits};
    if (result.type == CLASSIC_VALUES_STRING) {
        const char *end = memchr(result.text, 0, sizeof result.text);
        if (!end || (size_t)(end - result.text) >= capacity) return false;
        memcpy(text, result.text, (size_t)(end - result.text) + 1);
        out->bits = 0;
    }
    return true;
}

static bool commit(void *ctx, uint64_t receipt, uint32_t id) {
    DllSlot *s = ctx;
    (void)id;
    if (receipt != 1 || !s->call.ticket || !skyrim_vm_commit_begin(&s->call.scope)) return false;
    if (skse_classic_resident_commit(s->session, s->call.scope.epoch, s->call.ticket) != SKSE_RESIDENT_OK) {
        skyrim_vm_commit_end();
        return false;
    }
    s->call.ticket = 0;
    s->call.committing = true;
    return true;
}

static void discard(void *ctx, uint64_t receipt) {
    (void)receipt;
    DllSlot *s = ctx;
    if (!s->call.ticket) return;
    skse_classic_resident_discard(s->session, s->call.scope.epoch, s->call.ticket);
    s->call.ticket = 0;
    atomic_store(&s->failed, true);
}

static void finished(void *ctx, uint64_t receipt) {
    DllSlot *s = ctx;
    discard(ctx, receipt);
    if (s->call.committing) {
        skyrim_vm_commit_end();
        atomic_fetch_add(&s->calls, 1);
    } else atomic_fetch_add(&s->errors, 1);
    s->call = (DllCall){0};
}

static bool identifier(const char *name) {
    const char *allowed = "_ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    return name[0] && !(name[0] >= '0' && name[0] <= '9') && !name[strspn(name, allowed)];
}

/* Read each eligible class once. Never keep borrowed PEX bytes across reads. */
static SkyrimDllStatus match_scripts(const SkseClassicCatalog *catalog, SkyrimDllReadScript read_script,
    void *ctx, SksePexNative *natives, ClassicValueFunction *functions, SkyrimDllReport *report) {
    bool visited[SKSE_CLASSIC_CATALOG_MAX_ROWS] = {0};
    unsigned classes = 0;
    size_t budget = 32u << 20;
    report->skipped = (unsigned)catalog->count;
    for (size_t i = 0; i < catalog->count; ++i) {
        const SkseClassicDeclaration *first = catalog->rows + i;
        if (visited[i] || !identifier(first->class_name) || !skse_classic_resident_supported(first) ||
            first->count > CLASSIC_VALUES_ARGS) continue;
        if (++classes > 32) return SKYRIM_DLL_LIMIT;
        for (size_t j = i; j < catalog->count; ++j)
            if (!strcasecmp(first->class_name, catalog->rows[j].class_name)) visited[j] = true;
        const void *bytes = NULL;
        size_t length = 0;
        if (!read_script(ctx, first->class_name, &bytes, &length)) continue;
        if (length > budget || length > SKSE_PEX_MAX_BYTES) return SKYRIM_DLL_LIMIT;
        budget -= length;
        SksePexInventory pex = {.natives = natives, .native_capacity = SKSE_PEX_MAX_ROWS};
        SksePexStatus parsed = skse_pex_inspect(bytes, length, &pex);
        if (parsed == SKSE_PEX_NOMEM) return SKYRIM_DLL_FAILED;
        if (parsed != SKSE_PEX_OK) continue;
        for (size_t j = i; j < catalog->count; ++j) {
            const SkseClassicDeclaration *row = catalog->rows + j, *matched = NULL;
            if (strcasecmp(first->class_name, row->class_name) || !identifier(row->name) ||
                !skse_classic_resident_supported(row) || row->count > CLASSIC_VALUES_ARGS) continue;
            const SksePexNative *found = NULL;
            for (size_t k = 0; k < pex.native_count; ++k) {
                if (!skse_pex_text_equal(natives[k].script, row->class_name) ||
                    !skse_pex_text_equal(natives[k].name, row->name)) continue;
                if (found) return SKYRIM_DLL_CONFLICT;
                found = natives + k;
            }
            if (!found || skse_pex_match(found, catalog, &matched) != SKSE_PEX_MATCH || matched != row) continue;
            if (report->functions == CLASSIC_VALUES_FUNCTIONS) return SKYRIM_DLL_LIMIT;
            ClassicValueFunction *fn = functions + report->functions++;
            *fn = (ClassicValueFunction){.class_name = row->class_name, .name = row->name,
                .id = (uint32_t)j + 1, .result = (uint8_t)row->result, .count = row->count};
            for (size_t k = 0; k < row->count; ++k) fn->arguments[k] = (uint8_t)row->arguments[k];
            --report->skipped;
        }
    }
    if (!classes) report->reason = SKYRIM_DLL_REASON_TYPE;
    return report->functions ? SKYRIM_DLL_READY : SKYRIM_DLL_NO_MATCH;
}

SkyrimDllReport skyrim_classic_dll_prepare(const void *dll, size_t size, const char *basename,
                                          SkyrimDllReadScript read_script, void *ctx) {
    SkyrimDllReport r = {.slot = SKYRIM_DLL_SLOTS, .status = SKYRIM_DLL_FAILED};
    uint32_t uptime;
    if (!read_script || !classic_uptime(&uptime) || skse_classic_values_submitted()) return r;
    unsigned index = 0;
    while (index < SKYRIM_DLL_SLOTS && atomic_load(&slots[index].published)) ++index;
    if (index == SKYRIM_DLL_SLOTS || size > SKSE_RESIDENT_MAX_FILE) {
        r.status = SKYRIM_DLL_LIMIT;
        return r;
    }
    DllSlot *s = slots + index;
    SkseTrialResult trial = {0};
    SkseX86Result trace = {0};
    SkseResidentStatus opened = skse_classic_resident_open(dll, size, basename, 1, uptime,
                                                            &s->session, &trial, &trace);
    if (opened != SKSE_RESIDENT_OK) {
        if (opened == SKSE_RESIDENT_MEMORY || trial.image_status == SKSE_PE_NO_MEMORY) return r;
        if (trial.image_status == SKSE_PE_SIZE_LIMIT) {
            r.status = SKYRIM_DLL_LIMIT;
            return r;
        }
        r.status = SKYRIM_DLL_UNSUPPORTED;
        if (trial.image_status == SKSE_PE_UNAPPROVED_IMPORT || trial.image_status == SKSE_PE_UNSUPPORTED_IMPORTS ||
            trial.image_status == SKSE_PE_UNSUPPORTED_DELAY_IMPORTS || trial.image_status == SKSE_PE_ORDINAL_IMPORT ||
            trial.image_status == SKSE_PE_BOUND_IMPORT) {
            r.reason = SKYRIM_DLL_REASON_IMPORT;
            _Static_assert(sizeof r.missing_library == SKSE_PE_MAX_IMPORT_NAME &&
                           sizeof r.missing_symbol == SKSE_PE_MAX_IMPORT_NAME, "import name size");
            memcpy(r.missing_library, trial.dependencies.requested, sizeof r.missing_library - 1);
            memcpy(r.missing_symbol, trial.dependencies.import_symbol, sizeof r.missing_symbol - 1);
        }
        else {
            const SkseX86Result *phases[] = {&trial.tls_fault, &trial.attach, &trial.query, &trial.load, &trace};
            for (size_t i = 0; i < sizeof phases / sizeof phases[0]; ++i) {
                if (report_stop(&r, phases[i]->failed_service)) return r;
                if (phases[i]->protection_address) r.reason = SKYRIM_DLL_REASON_ENGINE;
                else if (phases[i]->work && phases[i]->status != SKSE_X86_OK)
                    r.reason = SKYRIM_DLL_REASON_EXECUTION;
            }
            if (trial.unavailable_interface && !r.reason) {
                r.reason = SKYRIM_DLL_REASON_INTERFACE;
                r.interface_id = trial.unavailable_interface;
            }
            if (trial.status == SKSE_TRIAL_ENGINE_HOOKS_OBSERVED) r.reason = SKYRIM_DLL_REASON_ENGINE;
            if (!r.reason && opened == SKSE_RESIDENT_REGISTRATION) r.reason = SKYRIM_DLL_REASON_REGISTRATION;
        }
        return r;
    }
    r.deferred = skse_classic_resident_deferred(s->session);
    ClassicValueFunction functions[CLASSIC_VALUES_FUNCTIONS];
    SksePexNative *natives = calloc(SKSE_PEX_MAX_ROWS, sizeof *natives);
    if (natives) {
        r.status = match_scripts(skse_classic_resident_catalog(s->session), read_script, ctx, natives, functions, &r);
        free(natives);
    }
    if (r.status == SKYRIM_DLL_READY) {
        const ClassicValueRequest request = {.epoch = 1, .functions = functions, .count = r.functions,
            .read_guest = classic_guest_read, .copy_string = classic_guest_copy_string, .owns_frame = owns_frame,
            .invoke = invoke, .commit = commit, .discard = discard, .finished = finished, .context = s};
        if (skse_classic_values_request_for_provider(CLASSIC_VALUE_PROVIDER_DLL_FIRST + index, &request)) {
            r.slot = index;
            s->metadata = r;
            atomic_store(&s->published, true);
            return r;
        }
        r.status = SKYRIM_DLL_CONFLICT;
    }
    r.skipped += r.functions;
    r.functions = 0;
    skse_classic_resident_close(s->session);
    s->session = NULL;
    return r;
}

SkyrimDllReport skyrim_classic_dll_status(unsigned index) {
    if (index >= SKYRIM_DLL_SLOTS || !atomic_load(&slots[index].published))
        return (SkyrimDllReport){.status = SKYRIM_DLL_FAILED, .slot = SKYRIM_DLL_SLOTS};
    DllSlot *s = slots + index;
    SkyrimDllReport r = s->metadata;
    r.calls = atomic_load(&s->calls);
    r.errors = atomic_load(&s->errors);
    if (atomic_load(&s->failed)) {
        r.status = SKYRIM_DLL_FAILED;
        r.reason = s->fault;
        report_stop(&r, s->stopped_service);
    }
    else if (skse_classic_values_submitted()) r.status = SKYRIM_DLL_LINKED;
    return r;
}

void skyrim_classic_dll_retire(void) {
    for (unsigned i = 0; i < SKYRIM_DLL_SLOTS; ++i) {
        DllSlot *s = slots + i;
        if (!s->session || !skse_classic_values_retire_for_provider(CLASSIC_VALUE_PROVIDER_DLL_FIRST + i, 1)) continue;
        atomic_store(&s->failed, true);
        skse_classic_resident_close(s->session);
        s->session = NULL;
    }
}
