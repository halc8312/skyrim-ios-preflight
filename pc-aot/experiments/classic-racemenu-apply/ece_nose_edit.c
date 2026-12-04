/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_edit.h"
#include "ece_geometry_lease.h"
#include "ece_nose_preview.h"
#include "ece_stock_pairs.h"
#include "ece_tri_lease_stock.h"
#include "mod_ece_slot.h"
#include "mod_ece_race.h"
#include "mod_ece_tri_host.h"
#include "rt.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    PLAYER = 0x1B2E8E4, PLAYER_TABLE = 0x10D201C, GET_FACE = 0x731590,
    MENU_TABLE = 0x10E7404,
    NAME = 0x1B18B94, SET_SLIDER = 0x87F6E0, GET_BASE = 0x44D240,
    NPC_TABLE = 0x10A5964, MARK_NPC = 0x55B970, SAVE_SERVICE = 0x1B2E38C, TLS_INDEX = 0x1BBEB54,
    HAS_OVERRIDE = 0x5681C0, OVERRIDE_LIST = 0x568280, OVERRIDE_COUNT = 0x5682F0,
    ROW_STRIDE = 20, SLIDER_STRIDE = 0x134, MAX_TOTAL_VERTICES = 4096,
    DEFAULT_MORPHS = 0x1B11128, MORPH_BYTES = (19 + 4) * 4, MAX_SLIDERS = 256
};

static atomic_bool discard_required, restored;
static atomic_flag editing = ATOMIC_FLAG_INIT;

bool ece_nose_edit_must_discard(void) { return atomic_load(&discard_required); }

EceNoseEditResult ece_nose_edit_discard(void) {
    atomic_store(&discard_required, true);
    return ECE_EDIT_DISCARD_REQUIRED;
}

/* Keep release state alive if an invariant fails during cleanup. */
static _Thread_local struct {
    EceGeometryLease geometry;
    bool busy, interrupted;
} update;

typedef struct {
    CPU *cpu;
    uint8_t *memory;
    EceNoseOwnerOps ops;
    void *context;
    EceNoseRequest request;
    bool ran, restored, failed_release, failed_unlock;
} Edit;

static bool live(const Edit *e) {
    return !update.interrupted && MEM && e->memory == MEM && rt_current_cpu() == e->cpu &&
           !ece_nose_edit_must_discard();
}

static bool field(const Edit *e, uint32_t addr, uint32_t off, void *out, size_t size) {
    return addr >= 0x10000 && !(addr & 3) && size &&
           (uint64_t)addr + off + size <= GUEST_VA_END && e->ops.read(e->context, addr + off, out, size);
}

static bool word(const Edit *e, uint32_t addr, unsigned off, uint32_t *out) {
    return field(e, addr, off, out, sizeof *out);
}

static bool equals(const Edit *e, uint32_t addr, unsigned off, uint32_t expected) {
    uint32_t n;
    return word(e, addr, off, &n) && n == expected;
}

static bool byte(const Edit *e, uint32_t addr, unsigned off, uint8_t mask, uint8_t expected) {
    uint8_t b;
    return field(e, addr, off, &b, 1) && (b & mask) == expected;
}

/* For static player base 7, the stock MarkChanged virtual method delegates
 * to f_451000 and f_678A80. The menu refreshes the actor even on refusal.
 * Reject known suppression or stale owner addresses before touching the
 * face. A later stock mark must still be observed for this same update. */
static bool change_ready(const Edit *e, EceNoseRequest *r) {
    uint32_t base = r->target.scope.base, slots, index, flags, readable;
    r->teb = e->cpu->fs_base;
    return equals(e, base, 0, NPC_TABLE) && equals(e, NPC_TABLE, 0x28, MARK_NPC) &&
           word(e, base, 8, &flags) && !(flags & 0x4000u) &&
           word(e, SAVE_SERVICE, 0, &r->save_service) &&
           byte(e, r->save_service, 0x3F0, 1, 0) && word(e, r->save_service, 0x3E8, &r->change_map) &&
           word(e, r->change_map, 0x18, &readable) &&
           word(e, r->teb, 0x2C, &slots) && word(e, TLS_INDEX, 0, &index) &&
           (uint64_t)slots + (uint64_t)index * 4 + 4 <= GUEST_VA_END &&
           word(e, slots, index * 4, &r->thread_data) && byte(e, r->thread_data, 0x334, 1, 0);
}

static bool describe_fields(const Edit *e, EceNoseRequest *r, bool partial) {
    for (unsigned i = 0; i < r->fields; ++i) {
        const SkyrimEceCommitField *f = &r->edit[i];
        if (f->field >= SKYRIM_ECE_COMMIT_FIELDS || f->index >= r->slider_count ||
            (i && f->field <= r->edit[i - 1].field)) return false;
        const uint32_t d = r->sliders + f->index * SLIDER_STRIDE;
        float shown;
        if (!equals(e, d, 0x14, 2) || !equals(e, d, 0x120, f->field) ||
            !field(e, r->morphs, 4 * f->field, &r->previous[i], 4) ||
            !field(e, d, 0x12C, &shown, 4) || !field(e, d, 0, &r->minimum[i], 4) ||
            !field(e, d, 4, &r->maximum[i], 4) ||
            !(r->minimum[i] >= -1 && r->maximum[i] <= 1 && r->minimum[i] < r->maximum[i]) ||
            !(shown >= r->minimum[i] && shown <= r->maximum[i]) || !isfinite(r->previous[i]) ||
            (!partial && memcmp(&shown, &r->previous[i], sizeof shown)) ||
            !(r->chosen[i] >= r->minimum[i] && r->chosen[i] <= r->maximum[i]))
            return false;
    }
    return true;
}

/* A live selection must already be held. Menu and NPC values may
 * disagree only in a post-stock inspection for partial writes. */
static bool describe(const Edit *e, EceNoseRequest *r, bool partial) {
    const EceNoseTarget *t = &r->target;
    const SkyrimRaceMenuScope *s = &t->scope;
    uint32_t row, rows, n, table, label, race_id;
    if (!r->fields || r->fields > SKYRIM_ECE_COMMIT_FIELDS ||
        !s->profile_generation || !s->menu_generation || !t->face || !t->count ||
        t->count > ECE_HEAD_PART_LIMIT || !t->up || !t->down || t->up == t->down ||
        !equals(e, PLAYER, 0, s->actor) || !equals(e, s->actor, 0, PLAYER_TABLE) ||
        !equals(e, PLAYER_TABLE, 0x184, GET_FACE) || !equals(e, s->actor, 0x24, s->base) ||
        !equals(e, s->base, 0xC, 7) || !byte(e, s->base, 0x12, 255, 0x2B) ||
        !word(e, s->menu, 0xF4, &r->sex) || r->sex>1 || !byte(e, s->base, 0x24, 1, r->sex) || !word(e, s->actor, 0x130, &r->race) ||
        !equals(e, s->base, 0xC4, r->race) || !byte(e, r->race, 0x12, 255, 0x0E) ||
        !word(e, r->race, 0xC, &race_id) || !skyrim_ece_race_head(race_id,r->sex!=0) ||
        !equals(e, s->menu, 0, MENU_TABLE) ||
        !byte(e, s->menu, 0x10, 0x40, 0x40) ||
        !word(e, s->menu, skyrim_ece_race_rows(r->sex!=0), &rows) ||
        !word(e, s->menu, skyrim_ece_race_rows(r->sex!=0)+8, &n) ||
        !word(e, s->menu, 0xE4, &row) || row >= n ||
        (uint64_t)rows + (uint64_t)row * ROW_STRIDE + ROW_STRIDE > GUEST_VA_END ||
        !equals(e, rows, row * ROW_STRIDE, r->race) || !byte(e, rows, row * ROW_STRIDE + 0x10, 255, 1) ||
        !word(e, rows, row * ROW_STRIDE + 0xC, &n) || n > MAX_SLIDERS || t->index >= n ||
        !word(e, rows, row * ROW_STRIDE + 4, &table) || table < 0x10000 ||
        (uint64_t)table + (uint64_t)n * SLIDER_STRIDE > GUEST_VA_END)
        return false;
    r->row = rows + row * ROW_STRIDE;
    r->sliders = table;
    r->slider_count = n;
    const uint32_t d = table + t->index * SLIDER_STRIDE;
    if (!word(e, NAME, 0, &label) || !label || !equals(e, d, 0x18, label) ||
        !equals(e, d, 0x14, 2) || !equals(e, d, 0x120, 1) ||
        !word(e, s->base, 0x15C, &r->morphs) || r->morphs == DEFAULT_MORPHS ||
        !describe_fields(e, r, partial) ||
        !field(e, t->list, 0, r->parts, 4 * t->count)) return false;
    return change_ready(e, r) && live(e);
}

/* current publishes a fresh selection outside the locks. During a lock
 * the owner pins it, so check the raw scene/menu edges without callbacks
 * that could reacquire game locks. */
static bool matches(const Edit *e, const float *expected, bool locked) {
    const EceNoseRequest *old = &e->request;
    EceNoseRequest now = *old;
    if (!live(e) || (!locked && !e->ops.current(e->context, &now.target))) return false;
    const EceNoseTarget *a = &old->target, *b = &now.target;
    return a->scope.profile_generation == b->scope.profile_generation &&
           a->scope.menu_generation == b->scope.menu_generation && a->scope.menu == b->scope.menu &&
           a->scope.actor == b->scope.actor && a->scope.base == b->scope.base &&
           a->face == b->face && a->list == b->list && a->count == b->count && a->index == b->index &&
           a->down == b->down && a->up == b->up && describe(e, &now, !expected) && old->race == now.race && old->sex == now.sex &&
           old->row == now.row && old->sliders == now.sliders && old->slider_count == now.slider_count &&
           old->morphs == now.morphs &&
           old->save_service == now.save_service && old->change_map == now.change_map &&
           old->teb == now.teb && old->thread_data == now.thread_data &&
           !memcmp(old->minimum, now.minimum, old->fields * sizeof(float)) &&
           !memcmp(old->maximum, now.maximum, old->fields * sizeof(float)) &&
           !memcmp(old->parts, now.parts, 4 * b->count) &&
           (!expected || !memcmp(now.previous, expected, old->fields * sizeof(float)));
}

/* The adapter already checked the current CPU, stack bounds and service.
 * Retain this thread's guest TLS. Queries can take game locks, so perform
 * them outside the short CPU-buffer lock intervals. */
static uint32_t query(const Edit *e, uint32_t fn, uint32_t receiver, const uint32_t *arg) {
    CPU saved = *e->cpu;
    e->cpu->r[1] = receiver;
    const uint32_t result = rt_invoke(e->cpu, fn, arg ? 1 : 0, arg);
    *e->cpu = saved;
    return result;
}

static bool stock_names(const Edit *e) {
    /* f_5610F0 supplies plain strings, which the slider interns before
     * selection. Their addresses need not equal the retained names. */
    uint32_t down, up;
    char a[sizeof("NoseDown")], b[sizeof("NoseUp")];
    return equals(e, 0x12593B4, 0, 2) && word(e, 0x12593B8, 0, &down) &&
           word(e, 0x12593BC, 0, &up) &&
           field(e, down, 0, a, sizeof a) && !memcmp(a, "NoseDown", sizeof a) &&
           field(e, up, 0, b, sizeof b) && !memcmp(b, "NoseUp", sizeof b);
}

static bool current(Edit *e, const float *expected) {
    const EceNoseTarget *t = &e->request.target;
    const uint32_t actor = t->scope.actor, base = t->scope.base;
    if (!matches(e, expected, false) || !ece_tri_stock_current(e->cpu) ||
        query(e, GET_BASE, actor, NULL) != base || query(e, GET_FACE, actor, NULL) != t->face) return false;
    /* Classic uses NPC overrides when selected. The default part list
     * by itself cannot prove what the next stock visitor will use. */
    if ((uint8_t)query(e, HAS_OVERRIDE, base, NULL)) {
        if (query(e, OVERRIDE_LIST, 0, &base) != t->list ||
            query(e, OVERRIDE_COUNT, 0, &base) != t->count) return false;
    } else if (!equals(e, base, 0x14C, t->list) || !byte(e, base, 0x150, 255, (uint8_t)t->count)) {
        return false;
    }
    return matches(e, expected, false) && stock_names(e) && ece_tri_stock_current(e->cpu);
}

static bool enter(void) {
    if (update.busy) { update.interrupted = true; return false; }
    if (atomic_flag_test_and_set(&editing)) return false;
    if (ece_nose_edit_must_discard() || atomic_load(&restored)) {
        atomic_flag_clear(&editing);
        return false;
    }
    update.busy = true;
    update.interrupted = false;
    return true;
}

static void leave(void) {
    update.busy = false;
    atomic_flag_clear(&editing);
}

static bool prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                    const SkyrimEceFaceCommit *face, float nose) {
    CPU *cpu = rt_current_cpu();
    if (!request || request->pending || !cpu || !ops || !ops->read || !ops->current ||
        (face && (ops->writable || !face->fields || face->fields > SKYRIM_ECE_COMMIT_FIELDS)) ||
        !enter()) return false;
    Edit e = {.cpu = cpu, .memory = MEM, .ops = *ops, .context = context};
    EceNoseRequest r = {.fields = face ? face->fields : 1, .face = face != NULL};
    bool ok = live(&e) && e.ops.current(e.context, &r.target);
    if (face) {
        memcpy(r.edit, face->edit, r.fields * sizeof *r.edit);
        for (unsigned i = 0; i < r.fields; ++i) memcpy(&r.chosen[i], &r.edit[i].bits, sizeof(float));
    } else {
        r.edit[0] = (SkyrimEceCommitField){.field = 1, .index = r.target.index};
        r.chosen[0] = nose;
    }
    ok = ok && describe(&e, &r, false);
    if (ok && face) {
        ok = r.target.scope.actor == face->anchor.actor && r.target.scope.base == face->anchor.base &&
             r.target.index == face->anchor.index && r.sliders == face->anchor.table &&
             r.slider_count == face->anchor.count;
        for (unsigned i = 0; ok && i < r.fields; ++i)
            if (r.chosen[i] == r.previous[i] && memcmp(&r.chosen[i], &r.previous[i], sizeof(float))) ok = false;
    }
    if (ok) {
        r.owner = cpu;
        r.recovery = ops->writable != NULL;
        r.pending = true;
        *request = r;
    }
    leave();
    return ok;
}

bool ece_nose_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                           const char *slot, size_t length) {
    float nose;
    return skyrim_ece_slot_stock_nose_height(slot, length, &nose) == SKYRIM_ECE_SLOT_OK &&
           prepare(request, ops, context, NULL, nose);
}

bool ece_stock_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                            const SkyrimEceFaceCommit *face) {
    return face && prepare(request, ops, context, face, 0);
}

static bool read_held(void *ctx, uint32_t address, void *out, size_t size) {
    const Edit *e = ctx;
    return e->ops.read(e->context, address, out, size);
}

static uint32_t lookup(void *ctx, uint32_t path, uint16_t vertices) {
    return ece_tri_stock_lookup(((Edit *)ctx)->cpu, path, vertices);
}

static void release(void *ctx, uint32_t entry) {
    Edit *e = ctx;
    if (!e->failed_unlock && !ece_tri_stock_release(e->cpu, entry)) e->failed_release = true;
}

static bool source(void *ctx, const EceHeadPart *p, uint32_t entry, uint32_t tri, EceTriSource *out) {
    Edit *e = ctx;
    SkyrimEcePartInfo info;
    const uint64_t serial = skyrim_ece_tri_part_source(e->cpu, p->tri_path, entry, tri, &info);
    if (!serial || !info.vertices || info.vertices > ECE_NOSE_MAX_VERTICES) return false;
    const bool absent = info.nose_down == SKYRIM_ECE_MORPH_ABSENT && info.nose_up == SKYRIM_ECE_MORPH_ABSENT;
    if (!absent && (info.nose_down < 0 || info.nose_up < 0 ||
                    info.nose_down > UINT8_MAX || info.nose_up > UINT8_MAX)) return false;
    *out = (EceTriSource){serial, info.vertices, info.records, absent ? 0 : (uint8_t)info.nose_down,
                          absent ? 0 : (uint8_t)info.nose_up, absent};
    return true;
}

enum {
    MAX_RANGES = 3 + (2 + 4 * SKYRIM_ECE_COMMIT_FIELDS) * ECE_HEAD_PART_LIMIT,
    MAX_CHECKED_BYTES = 512 * 1024
};

/* Within a checked region only [first, first + length) is a possible
 * destination. Everything else must remain byte-identical. */
typedef struct {
    uint32_t address, size, first, length;
    size_t offset;
} Range;

typedef struct {
    Range ranges[MAX_RANGES];
    unsigned count, head;
    size_t bytes, npc, shown, extra[ECE_HEAD_PART_LIMIT];
    EceSignedRecord signs[ECE_HEAD_PART_LIMIT][SKYRIM_ECE_COMMIT_FIELDS][2];
    uint8_t *before, *removed, *expected, *actual;
} Plan;

static size_t npc_offset(const Plan *p, const EceNoseRequest *r, unsigned i) {
    return p->npc + 4 * r->edit[i].field;
}

static size_t menu_offset(const Plan *p, const EceNoseRequest *r, unsigned i) {
    return p->shown + r->edit[i].index * SLIDER_STRIDE + 0x12C;
}

static bool track(Plan *p, uint32_t address, unsigned size, unsigned first, unsigned length) {
    if (!size || address < 0x10000 || (address & 3) || (uint64_t)address + size > GUEST_VA_END ||
        first > size || length > size - first || p->count >= MAX_RANGES ||
        size > MAX_CHECKED_BYTES - p->bytes || ((size + 3u) & ~3u) > MAX_CHECKED_BYTES - p->bytes)
        return false;
    for (unsigned i = 0; i < p->count; ++i) {
        const Range *r = &p->ranges[i];
        if ((length || r->length) && address < r->address + r->size && r->address < address + size)
            return false;
    }
    p->ranges[p->count++] = (Range){address, size, first, length, p->bytes};
    p->bytes += (size + 3u) & ~3u;
    return true;
}

/* Preserve the ordinary record and the exact packed deltas/run markers
 * used by the preview. Source generations are authenticated separately. */
static bool track_record(Edit *e, Plan *p, uint32_t record, unsigned n) {
    uint32_t address, stored, runs;
    return word(e, record, 8, &address) && word(e, record, 0x18, &stored) &&
           stored && stored <= n && word(e, record, 0x20, &runs) && runs <= n / 4 &&
           track(p, record, 36, 0, 0) && track(p, address, stored * 6 + runs, 0, 0);
}

static bool plan(Edit *e, const EceTriLeaseSet *set, Plan *p) {
    const EceNoseRequest *r = &e->request;
    const EceGeometryLease *g = &update.geometry;
    if (!set->count || set->count > ECE_HEAD_PART_LIMIT || set->count != g->layout.count ||
        g->model_count < set->count || !track(p, r->row, ROW_STRIDE, 0, 0)) return false;
    p->npc = p->bytes;
    if (!track(p, r->morphs, MORPH_BYTES, r->face ? 0 : 4, r->face ? MORPH_BYTES : 4)) return false;
    unsigned value = r->target.index * SLIDER_STRIDE + 0x12C;
    const unsigned table_size = r->slider_count * SLIDER_STRIDE;
    p->shown = p->bytes;
    if (!track(p, r->sliders, table_size, r->face ? 0 : value, r->face ? table_size : 4)) return false;
    EceStockPair pairs[SKYRIM_ECE_COMMIT_FIELDS];
    if (r->face && !ece_stock_pairs_read(read_held, e, r->edit, r->fields, pairs)) return false;
    uint32_t race_id;
    if (!word(e, r->race, 0xC, &race_id)) return false;
    const uint32_t head_id = skyrim_ece_race_head(race_id,r->sex!=0);
    if (!head_id) return false;
    const unsigned head_vertices = r->sex ? 996u : 898u;
    unsigned total = 0;
    p->head = set->count;
    for (unsigned i = 0; i < set->count; ++i) {
        const EceTriLease *l = &set->leases[i];
        const EceGeometryModel *m = &g->models[i];
        const unsigned n = l->part.vertices;
        uint32_t form, kind;
        if (!word(e, l->part.part, 0xC, &form) || !word(e, l->part.part, 0x3C, &kind) ||
            m->part != l->part.part || m->geometry != l->part.geometry ||
            m->linked_tri != l->tri || n > MAX_TOTAL_VERTICES - total ||
            !track(p, m->positions, n * 12, 0, 0)) return false;
        total += n;
        if (form == head_id || kind == 1 || n == head_vertices) {
            if (p->head != set->count || form != head_id || kind != 1 || n != head_vertices ||
                l->source.without_nose || l->source.records != (r->sex ? 124u : 134u) ||
                l->source.down_index != 12 || l->source.up_index != 13) return false;
            p->head = i;
        }
        EceSignedRecord (*signs)[2] = p->signs[i];
        if (r->face) {
            if (!ece_stock_part_records(read_held, e, l, pairs, r->fields, signs)) return false;
        } else {
            EceSignState state = l->source.without_nose ? ECE_SIGN_VERIFIED_ABSENT : ECE_SIGN_PRESENT;
            signs[0][0] = (EceSignedRecord){state, l->down};
            signs[0][1] = (EceSignedRecord){state, l->up};
        }
        bool moves = false;
        for (unsigned j = 0; j < r->fields; ++j) {
            if (i == p->head && (!signs[j][0].address && !signs[j][1].address)) return false;
            if (r->chosen[j] == r->previous[j]) continue;
            for (unsigned k = 0; k < 2; ++k) {
                if (!signs[j][k].address) continue;
                if (!track_record(e, p, signs[j][k].address, n)) return false;
                moves = true;
            }
        }
        if (!m->extra && !m->extra_positions && !moves) continue;
        p->extra[i] = p->bytes;
        if (!m->extra || m->extra_vertices != n || m->extra_capacity < n ||
            m->extra_capacity > MAX_TOTAL_VERTICES ||
            !track(p, m->extra_positions, m->extra_capacity * 12, 0, moves ? n * 12 : 0))
            return false;
        for (unsigned j = 0; j < i; ++j)
            if (m->extra == g->models[j].extra) return false;
    }
    return p->head != set->count;
}

static bool sample(Edit *e, const Plan *p, uint8_t *out) {
    for (unsigned i = 0; i < p->count; ++i) {
        const Range *r = &p->ranges[i];
        if (!field(e, r->address, 0, out + r->offset, r->size) ||
            (r->length && e->ops.writable && !e->ops.writable(e->context, r->address + r->first, r->length)))
            return false;
    }
    return live(e);
}

static bool unlock(Edit *e) {
    if (ece_geometry_unlock(&update.geometry)) return true;
    e->failed_unlock = true;
    return false;
}

static bool snapshot(Edit *e, const Plan *p, uint8_t *out) {
    if (!ece_geometry_lock(&update.geometry)) return false;
    bool ok = matches(e, e->request.previous, true) && sample(e, p, out);
    return unlock(e) && ok;
}

/* Preview reads the checkpoint, never live record bytes. */
static bool saved_bytes(void *ctx, uint32_t address, void *out, size_t size) {
    const Plan *p = ctx;
    for (unsigned i = 0; i < p->count; ++i) {
        const Range *r = &p->ranges[i];
        if (!r->length && r->address == address && r->size == size) {
            memcpy(out, p->before + r->offset, size);
            return true;
        }
    }
    return false;
}

static bool predict(const EceNoseRequest *r, const EceTriLeaseSet *set, Plan *p) {
    memcpy(p->expected, p->before, p->bytes);
    if (p->removed) memcpy(p->removed, p->before, p->bytes);
    for (unsigned j = 0; j < r->fields; ++j) {
        const size_t npc = npc_offset(p, r, j), shown = menu_offset(p, r, j);
        const float before = r->previous[j], chosen = r->chosen[j];
        if (memcmp(p->before + npc, &before, 4) || memcmp(p->before + shown, &before, 4)) return false;
        if (before == chosen) continue;
        memcpy(p->expected + npc, &chosen, 4);
        memcpy(p->expected + shown, &chosen, 4);
        const bool crossing = (before < 0 && chosen > 0) || (before > 0 && chosen < 0);
        for (unsigned i = 0; i < set->count; ++i) {
            if (!p->extra[i]) continue;
            const unsigned vertices = set->leases[i].part.vertices;
            const EceSignedRecord *signs = p->signs[i][j];
            float *final = (float *)(p->expected + p->extra[i]);
            if (!ece_signed_pair_preview(saved_bytes, p, signs[0], signs[1], vertices, before, chosen, final) ||
                (p->removed && crossing &&
                 !ece_signed_pair_preview(saved_bytes, p, signs[0], signs[1], vertices, before, 0.0f,
                                          (float *)(p->removed + p->extra[i]))))
                return false;
        }
    }
    /* The original nose trial requires a visible displacement. Batch
     * playback also accepts stock's scalar-only updates within its deadband. */
    const size_t head = p->extra[p->head];
    return head && (r->face ||
        memcmp(p->expected + head, p->before + head, set->leases[p->head].part.vertices * 12u));
}

/* This is an exact restore, never a second slider invocation or an
 * inverse morph. Validate ALL components before the first store.
 * 561180 writes the chosen NPC scalar before 87F6E0 writes the menu
 * scalar. The temporary zero on crossing exists only on the stack. */
static bool restore_locked(Edit *e, Plan *p) {
    if (!e->request.recovery || !e->ops.writable) return false;
    const size_t npc = npc_offset(p, &e->request, 0), shown = menu_offset(p, &e->request, 0);
    if (!memcmp(p->actual + npc, p->before + npc, 4) &&
        memcmp(p->actual + shown, p->before + shown, 4)) return false;
    for (unsigned i = 0; i < p->count; ++i) {
        const Range *r = &p->ranges[i];
        size_t begin = r->offset, first = begin + r->first, end = first + r->length;
        if (memcmp(p->before + begin, p->actual + begin, r->first) ||
            memcmp(p->before + end, p->actual + end, r->size - r->first - r->length)) return false;
        for (size_t k = first; k < end; k += 4) {
            if (memcmp(p->actual + k, p->before + k, 4) &&
                memcmp(p->actual + k, p->removed + k, 4) &&
                memcmp(p->actual + k, p->expected + k, 4)) return false;
        }
        if (r->length && memcmp(e->memory + r->address + r->first, p->actual + first, r->length))
            return false;
    }
    /* The owner pins each exact writable range through unlock. No
     * callback, allocation, or fallible write between these stores. */
    if (!live(e)) return false;
    for (unsigned i = 0; i < p->count; ++i) {
        const Range *r = &p->ranges[i];
        size_t first = r->offset + r->first;
        if (r->length && memcmp(p->before + first, p->actual + first, r->length))
            memcpy(e->memory + r->address + r->first, p->before + first, r->length);
    }
    return matches(e, e->request.previous, true) && sample(e, p, p->actual) &&
           !memcmp(p->actual, p->before, p->bytes);
}

static bool postflight(Edit *e, const EceTriLeaseSet *set, Plan *p) {
    /* Keep the original geometry, model and TRI references throughout.
     * Never reacquire replacement objects to repair an old selection. */
    if (!current(e, NULL) || !ece_tri_lease_recheck(set) || !ece_geometry_lock(&update.geometry)) return false;
    bool ok = matches(e, NULL, true) && sample(e, p, p->actual);
    if (ok && memcmp(p->actual, p->expected, p->bytes)) {
        ok = restore_locked(e, p);
        e->restored = ok;
    }
    if (!unlock(e) || !ok) return false;
    const float *expected = e->restored ? e->request.previous : e->request.chosen;
    return current(e, expected) && ece_geometry_current(&update.geometry) && live(e);
}

static bool adjust(Edit *e, const EceTriLeaseSet *set, Plan *p) {
    const EceNoseRequest *r = &e->request;
    if (!snapshot(e, p, p->before) || !predict(r, set, p) ||
        !current(e, r->previous) || !ece_tri_lease_recheck(set) ||
        !snapshot(e, p, p->actual) || memcmp(p->before, p->actual, p->bytes) ||
        !matches(e, r->previous, false) || !ece_tri_stock_current(e->cpu) || !live(e)) return false;

    /* Only stock applies the edit. Its resource lookups must be outside
     * the ordered CPU write locks. Stop on the first stale or partial store. */
    float progress[SKYRIM_ECE_COMMIT_FIELDS];
    memcpy(progress, r->previous, r->fields * sizeof(float));
    for (unsigned i = 0; i < r->fields; ++i) {
        if (r->chosen[i] == r->previous[i]) continue;
        uint32_t args[] = {0, r->edit[i].index};
        memcpy(&args[0], &r->chosen[i], 4);
        const CPU saved = *e->cpu;
        e->cpu->r[1] = r->target.scope.menu;
        e->ran = true;
        rt_invoke(e->cpu, SET_SLIDER, 2, args);
        *e->cpu = saved;
        progress[i] = r->chosen[i];
        if (r->face && !matches(e, progress, false)) return false;
    }
    return postflight(e, set, p);
}

static bool inspect(void *ctx, const EceTriLeaseSet *set) {
    Edit *e = ctx;
    if (!live(e)) return false;
    Plan *p = calloc(1, sizeof *p);
    if (!p) return false;
    bool ok = plan(e, set, p);
    const bool recovery = e->request.recovery;
    if (ok) p->before = calloc(recovery ? 4 : 3, p->bytes);
    if (p->before) {
        p->expected = p->before + p->bytes;
        p->actual = p->expected + p->bytes;
        if (recovery) p->removed = p->actual + p->bytes;
        ok = adjust(e, set, p);
    } else ok = false;
    free(p->before);
    free(p);
    return ok;
}

static EceNoseEditResult run(Edit *e) {
    const EceNoseRequest *r = &e->request;
    const EceNoseTarget *t = &r->target;
    if (!matches(e, r->previous, false)) return ECE_EDIT_REFUSED;
    bool changed = false;
    for (unsigned i = 0; i < r->fields; ++i) changed |= r->chosen[i] != r->previous[i];
    if (!changed) return ECE_EDIT_UNCHANGED;
    if (!ece_geometry_acquire(&update.geometry, e->cpu, t->face, t->list, t->count,
                              e->ops.read, e->context)) return ECE_EDIT_REFUSED;
    bool ok = false, released = false;
    if (!update.interrupted && ece_tri_stock_begin(e->cpu, e->ops.read, e->context)) {
        const EceTriLeaseOps ops = {read_held, lookup, release, source};
        ok = ece_tri_lease_visit(&update.geometry.layout, t->down, t->up, &ops, e, inspect, e);
        /* Do not decrement any TRI reference while a data lock may still
         * be held. In that exceptional case release geometry first. */
        if (e->failed_unlock) released = ece_geometry_release(&update.geometry);
        if ((!e->failed_unlock || released) && !ece_tri_stock_end(e->cpu)) {
            if (ece_tri_stock_active()) e->failed_release = true;
            ok = false;
        }
    }
    if (e->failed_unlock || !ece_geometry_release(&update.geometry) || e->failed_release)
        return ece_nose_edit_discard();
    if (!e->ran) return ECE_EDIT_REFUSED;
    if (!ok || !live(e)) return ece_nose_edit_discard();
    if (!e->restored) return ECE_EDIT_VERIFIED;
    atomic_store(&restored, true);
    return ECE_EDIT_RESTORED;
}

EceNoseEditResult ece_nose_edit_finish(EceNoseRequest *request, bool confirm, struct CPU *cpu,
                                      const EceNoseOwnerOps *ops, void *ctx) {
    if (ece_nose_edit_must_discard()) {
        if (request) *request = (EceNoseRequest){0};
        return ECE_EDIT_DISCARD_REQUIRED;
    }
    if (!request || !request->pending) return ECE_EDIT_REFUSED;
    EceNoseRequest saved = *request;
    *request = (EceNoseRequest){0};
    if (!confirm) return ECE_EDIT_CANCELLED;
    if (!cpu || cpu != saved.owner || rt_current_cpu() != cpu ||
        !ops || !ops->read || !ops->current || saved.recovery != (ops->writable != NULL) || !enter())
        return ece_nose_edit_must_discard() ? ECE_EDIT_DISCARD_REQUIRED : ECE_EDIT_REFUSED;
    Edit e = {.cpu = cpu, .memory = MEM, .ops = *ops, .context = ctx, .request = saved};
    EceNoseEditResult result = run(&e);
    leave();
    return ece_nose_edit_must_discard() ? ECE_EDIT_DISCARD_REQUIRED : result;
}
