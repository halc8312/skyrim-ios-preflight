/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#ifdef SKYRIM_IOS_MOD_HOOKS
#include "classic_vm_epoch.h"

/* Read copies of the original quest's two VM variables. VisitScripts and
 * ExtractValue retain the script/values during the corresponding calls.
 * Only the numeric recipient and owned native bytes survive this function. */
typedef struct {
    uint32_t object, registry, values, names;
    uint64_t handle;
    unsigned seen;
    bool extracted;
} ClassicQuestRead;
static _Thread_local ClassicQuestRead *quest_visit;
static pthread_once_t quest_thunks_once = PTHREAD_ONCE_INIT;
static uint32_t quest_visit_table;

static void quest_visitor_destroy(CPU *c) { RET(c->r[1], 1); }
static void quest_visitor_visit(CPU *c) {
    ClassicQuestRead *q = quest_visit;
    uint32_t script = ARG(0);
    if (!q || q->object != c->r[1] || !classic_color_address(script, 8)) RET(1, 2);
    uint32_t cls = M32(script + 4);
    static const char wanted[] = "zzCharacterMakingExtenderScript";
    if (!classic_color_address(cls, 8)) RET(1, 2);
    uint32_t name = M32(cls + 4);
    if (name < 0x10000 || name > GUEST_VA_END - sizeof wanted ||
        strncasecmp(str(name), wanted, sizeof wanted)) RET(1, 2);
    if (++q->seen != 1) RET(0, 2);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t var = q->names + 8 * i + 4;
        uint32_t index = skse_member(c, 0xc33e30, cls, 1, &var);
        if (index == UINT32_MAX) RET(0, 2);
        uint32_t args[] = {(uint32_t)q->handle, (uint32_t)(q->handle >> 32),
                           cls + 4, index, q->values + 8 * i};
        /* ExtractValue is slot 0x22 in LE 1.9.32 (immediately before QueueEvent). */
        if (!(uint8_t)skse_virtual(c, q->registry, 0x22, 5, args)) RET(0, 2);
    }
    q->extracted = true;
    RET(1, 2);
}

static void make_quest_thunks(void) {
    quest_visit_table = gmalloc(8);
    if (quest_visit_table) {
        M32(quest_visit_table) = rt_thunk(quest_visitor_destroy, "ECE.QuestVisitor.Destroy");
        M32(quest_visit_table + 4) = rt_thunk(quest_visitor_visit, "ECE.QuestVisitor.Visit");
    }
}

/* Match a specific loaded file, QUST and subscriber. Never broadcast an
 * editor write to arbitrary mods that also subscribe to the event name. */
static bool quest_recipient_for(CPU *cpu,uint32_t registry,const char *event,const char *callback,Registration *out) {
    static const char file_name[] = "CharacterMakingExtender.esp";
    uint32_t handler = M32(CLASSIC_DATA_HANDLER);
    if (!classic_color_address(handler, CLASSIC_LOADED_MODS + 255 * 4)) return false;
    uint32_t count = M32(handler + CLASSIC_LOADED_COUNT), quest_id = 0;
    if (count > 255) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t file = M32(handler + CLASSIC_LOADED_MODS + 4 * i);
        if (!classic_color_address(file, CLASSIC_FILE_INDEX + 1) || M8(file + CLASSIC_FILE_INDEX) != i ||
            strncasecmp(str(file + CLASSIC_FILE_NAME), file_name, sizeof file_name)) continue;
        if (quest_id) return false;
        quest_id = (i << 24) | 0xd64;
    }
    if (!quest_id) return false;
    uint32_t q = skse_member(cpu, 0x451a30, 0, 1, &quest_id);
    if (!classic_color_address(q, 0x14) || M8(q + 0x12) != 0x4d || M32(q + 0xc) != quest_id)
        return false;
    uint32_t policy = M32(0x1ba7008);
    if (!classic_color_address(policy, 4) || M32(policy) != 0x10eba1c) return false;
    const uint64_t h = (UINT64_C(0xffff) << 32) | quest_id;
    uint32_t args[] = {0x4d, quest_id, 0xffff};
    if (skse_virtual(cpu, policy, 8, 3, args) != q) return false;
    if (!event) {
        handle_ref(cpu, h, 1);
        *out = (Registration){.registry = registry, .handle = h};
        return true;
    }
    unsigned matches = 0;
    pthread_mutex_lock(&event_lock);
    for (const Registration *r = registrations; r; r = r->next) {
        if (r->registry == registry && r->kind == 2 && r->handle == h && r->name && r->callback &&
            !strcmp(r->name,event) && !strcmp(r->callback,callback)) ++matches;
    }
    if (matches == 1) handle_ref(cpu, h, 1);
    pthread_mutex_unlock(&event_lock);
    if (matches != 1) return false;
    *out = (Registration){.registry = registry, .handle = h};
    return true;
}

static bool quest_recipient(CPU *cpu,uint32_t registry,bool writing,Registration *out) {
    return quest_recipient_for(cpu,registry,writing?"ExCharGen_SetSliderPos":NULL,"OnExCharGen_SetSliderPos",out);
}
bool skse_ece_light_registered(CPU *cpu) {
    SkyrimVmScope vm;
    Registration r;
    if(!skyrim_vm_scope_current(&vm) ||
       !quest_recipient_for(cpu,vm.registry,"ExCharGen_SetLight","OnExCharGen_SetLight",&r)) return false;
    handle_ref(cpu,r.handle,0);
    return true;
}
static bool quest_copy_string(uint32_t value, char *output, size_t *size, bool *end) {
    if (M32(value) != 2) return false;
    uint32_t ptr = M32(value + 4);
    size_t n = 0;
    if (ptr) {
        if (ptr < 0x10000 || ptr >= GUEST_VA_END) return false;
        size_t room = GUEST_VA_END - ptr;
        n = strnlen(str(ptr), room < 4001 ? room : 4001);
        if (n == room || n > 4000 || (*end && n)) return false;
        memcpy(output + *size, str(ptr), n);
    }
    *size += n;
    if (n < 4000) *end = true;
    return true;
}

/* As in LE's VM array string formatter at C3A0D0, take the array's own
 * recursive lock while reading element strings. No host lock or guest
 * object allocation while that lock is held. */
static bool quest_read_values(CPU *cpu, uint32_t values, char *output, size_t *size) {
    uint32_t array = M32(values + 12);
    if (M32(values + 8) != 12 || !classic_color_address(array, 0x14 + 80) || M32(array + 8) != 10)
        return false;
    bool end = false;
    *size = 0;
    if (!quest_copy_string(values, output, size, &end)) return false;
    uint32_t lock = array + 0xc, zero = 0;
    skse_member(cpu, 0x401710, lock, 1, &zero);
    bool ok = true;
    for (unsigned i = 0; ok && i < 10; ++i) {
        uint32_t element = array + 0x14 + i * 8;
        if (!M32(element) && !M32(element + 4)) {
            /* An uninitialized tail in the authenticated String[] is empty.
             * Subsequent nonempty chunks still fail the continuity check. */
            end = true;
            continue;
        }
        ok = quest_copy_string(element, output, size, &end);
    }
    uint32_t depth = M32(lock + 4) - 1;
    M32(lock + 4) = depth;
    if (!depth) {
        const uint32_t release[] = {lock, 0, M32(lock)};
        skse_member(cpu, M32(0x106b14c), 0, 3, release);
    }
    output[*size] = 0;
    return ok;
}

/* Caller owns a 44,001-byte buffer, including the trailing NUL. */
bool skse_ece_quest_read(CPU *cpu, uint32_t registry, char *output, size_t *length) {
    Registration target;
    if (!cpu || !output || !length || quest_visit || !quest_recipient(cpu, registry, false, &target)) return false;
    pthread_once(&quest_thunks_once, make_quest_thunks);
    uint32_t scratch = quest_visit_table ? gmalloc(36) : 0;
    bool ok = false;
    if (scratch) {
        memset(GPTR(scratch), 0, 36);
        M32(scratch) = quest_visit_table;
        ClassicQuestRead query = {.object = scratch, .registry = registry, .handle = target.handle,
                                  .values = scratch + 4, .names = scratch + 20};
        vm_string(cpu, query.names, "faceDataHolder");
        vm_string(cpu, query.names + 8, "faceDataArray");
        uint32_t args[] = {(uint32_t)target.handle, (uint32_t)(target.handle >> 32), scratch};
        quest_visit = &query;
        skse_virtual(cpu, registry, 0x1a, 3, args);
        quest_visit = NULL;
        ok = query.seen == 1 && query.extracted && quest_read_values(cpu, query.values, output, length);
        for (unsigned i = 0; i < 4; ++i) vm_clear(cpu, scratch + 4 + 8 * i);
        gfree(scratch);
    }
    handle_ref(cpu, target.handle, 0);
    return ok;
}

bool skse_ece_quest_send(CPU *cpu, uint32_t registry, const char *data) {
    Registration target;
    if (!cpu || !data || !quest_recipient(cpu, registry, true, &target)) return false;
    uint32_t values = gmalloc(32);
    if (values) {
        memset(GPTR(values), 0, 32);
        vm_string(cpu, values, "ExCharGen_SetSliderPos");
        vm_string(cpu, values + 8, data);
        M32(values + 16) = 4;
        send_event(cpu, &target, "OnExCharGen_SetSliderPos", 4, values);
        for (unsigned i = 0; i < 4; ++i) vm_clear(cpu, values + i * 8);
        gfree(values);
    }
    handle_ref(cpu, target.handle, 0);
    return values != 0;
}
/* Identity is resolved on the guest thread for each write and read-back. */
bool skse_ece_quest_player(CPU *cpu, uint32_t *race_id, unsigned *sex, bool *preset33) {
    uint32_t actor = 0;
    if (!classic_player_head(cpu, &actor) || !classic_color_address(actor, 0x134)) return false;
    uint32_t base = M32(actor + 0x24);
    if (!classic_color_address(base, 0x160)) return false;
    uint32_t race = M32(base + 0xc4);
    if (race != M32(actor + 0x130) || !classic_color_address(race, 0x14) || M8(race + 0x12) != 0xe)
        return false;
    uint32_t id = M32(race + 0xc);
    if (!id || skse_member(cpu, 0x451a30, 0, 1, &id) != race) return false;
    *race_id = id;
    *sex = M8(base + 0x24) & 1u;
    uint32_t morphs = M32(base + 0x15c);
    *preset33 = classic_color_address(morphs, 92) && M32(morphs + 76) == 33;
    return true;
}

int skse_ece_quest_menu_mode(CPU *cpu) {
    uint32_t view = skse_menu_view("RaceSex Menu");
    uint32_t value = view ? gmalloc(16) : 0;
    if (!value) return false;
    memset(GPTR(value), 0, 16);
    skse_gfx_read(cpu, view, "_root.RaceSexMenuBaseInstance.RaceSexPanelsInstance.bExCharGenLimitedMode", value);
    int mode=(M32(value+4)&0x8f)==2 ? (M8(value+8) ? 1:2) : 0;
    skse_gfx_clean(cpu, value);
    gfree(value);
    return mode;
}
bool skse_ece_quest_limited(CPU *cpu) { return skse_ece_quest_menu_mode(cpu)==1; }
#endif
