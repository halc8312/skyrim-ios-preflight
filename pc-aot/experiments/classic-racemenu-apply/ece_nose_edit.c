/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_edit.h"
#include "ece_geometry_lease.h"
#include "ece_nose_preview.h"
#include "ece_tri_lease_stock.h"
#include "mod_ece_slot.h"
#include "mod_ece_tri_host.h"
#include "rt.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    PLAYER = 0x1B2E8E4, PLAYER_TABLE = 0x10D201C, GET_FACE = 0x731590,
    MENU_TABLE = 0x10E7404, NORD = 0x13746, HEAD = 0x51623,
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

/* A live selection must already be held. The two scalar values may
 * disagree only in a post-stock inspection for partial writes. */
static bool describe(const Edit *e, EceNoseRequest *r, bool partial) {
    const EceNoseTarget *t = &r->target;
    const SkyrimRaceMenuScope *s = &t->scope;
    uint32_t row, rows, n, table, label;
    if (!s->profile_generation || !s->menu_generation || !t->face || !t->count ||
        t->count > ECE_HEAD_PART_LIMIT || !t->up || !t->down || t->up == t->down ||
        !equals(e, PLAYER, 0, s->actor) || !equals(e, s->actor, 0, PLAYER_TABLE) ||
        !equals(e, PLAYER_TABLE, 0x184, GET_FACE) || !equals(e, s->actor, 0x24, s->base) ||
        !equals(e, s->base, 0xC, 7) || !byte(e, s->base, 0x12, 255, 0x2B) ||
        !byte(e, s->base, 0x24, 1, 1) || !word(e, s->actor, 0x130, &r->race) ||
        !equals(e, s->base, 0xC4, r->race) || !byte(e, r->race, 0x12, 255, 0x0E) ||
        !equals(e, r->race, 0xC, NORD) || !equals(e, s->menu, 0, MENU_TABLE) ||
        !byte(e, s->menu, 0x10, 0x40, 0x40) || !equals(e, s->menu, 0xF4, 1) ||
        !word(e, s->menu, 0xCC, &rows) || !word(e, s->menu, 0xD4, &n) ||
        !word(e, s->menu, 0xE4, &row) || row >= n ||
        (uint64_t)rows + (uint64_t)row * ROW_STRIDE + ROW_STRIDE > GUEST_VA_END ||
        !equals(e, rows, row * ROW_STRIDE, r->race) ||
        !word(e, rows, row * ROW_STRIDE + 0xC, &n) || n > MAX_SLIDERS || t->index >= n ||
        !word(e, rows, row * ROW_STRIDE + 4, &table) || table < 0x10000 ||
        (uint64_t)table + (uint64_t)n * SLIDER_STRIDE > GUEST_VA_END)
        return false;
    r->row = rows + row * ROW_STRIDE;
    r->sliders = table;
    r->slider_count = n;
    r->descriptor = table + t->index * SLIDER_STRIDE;
    const uint32_t d = r->descriptor;
    float shown;
    if (!word(e, NAME, 0, &label) || !label || !equals(e, d, 0x18, label) ||
        !equals(e, d, 0x14, 2) || !equals(e, d, 0x120, 1) ||
        !word(e, s->base, 0x15C, &r->morphs) || r->morphs == DEFAULT_MORPHS ||
        !field(e, r->morphs, 4, &r->previous, 4) || !field(e, d, 0x12C, &shown, 4) ||
        !field(e, d, 0, &r->minimum, 4) || !field(e, d, 4, &r->maximum, 4) ||
        !isfinite(shown) || !isfinite(r->previous) || (!partial && memcmp(&shown, &r->previous, 4)) ||
        !(r->minimum >= -1 && r->maximum <= 1 && r->minimum < r->maximum) ||
        shown < r->minimum || shown > r->maximum ||
        !field(e, t->list, 0, r->parts, 4 * t->count)) return false;
    return change_ready(e, r) && live(e);
}

/* current publishes a fresh selection outside the locks. During a lock
 * the owner pins it, so check the raw scene/menu edges without callbacks
 * that could reacquire game locks. */
static bool matches(const Edit *e, const float *expected, bool locked) {
    const EceNoseRequest *old = &e->request;
    EceNoseRequest now = {.target = old->target};
    if (!live(e) || (!locked && !e->ops.current(e->context, &now.target))) return false;
    const EceNoseTarget *a = &old->target, *b = &now.target;
    return a->scope.profile_generation == b->scope.profile_generation &&
           a->scope.menu_generation == b->scope.menu_generation && a->scope.menu == b->scope.menu &&
           a->scope.actor == b->scope.actor && a->scope.base == b->scope.base &&
           a->face == b->face && a->list == b->list && a->count == b->count && a->index == b->index &&
           a->down == b->down && a->up == b->up && describe(e, &now, !expected) && old->race == now.race &&
           old->row == now.row && old->sliders == now.sliders && old->slider_count == now.slider_count &&
           old->descriptor == now.descriptor && old->morphs == now.morphs &&
           old->save_service == now.save_service && old->change_map == now.change_map &&
           old->teb == now.teb && old->thread_data == now.thread_data &&
           old->minimum == now.minimum && old->maximum == now.maximum &&
           !memcmp(old->parts, now.parts, 4 * b->count) &&
           (!expected || !memcmp(&now.previous, expected, 4));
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

bool ece_nose_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                           const char *slot, size_t length) {
    CPU *cpu = rt_current_cpu();
    if (!request || request->pending || !cpu || !ops || !ops->read || !ops->current || !enter()) return false;
    Edit e = {.cpu = cpu, .memory = MEM, .ops = *ops, .context = context};
    EceNoseRequest r = {0};
    const bool ok = skyrim_ece_slot_stock_nose_height(slot, length, &r.chosen) == SKYRIM_ECE_SLOT_OK &&
                    live(&e) && e.ops.current(e.context, &r.target) && describe(&e, &r, false) &&
                    r.chosen >= r.minimum && r.chosen <= r.maximum;
    if (ok) {
        r.owner = cpu;
        r.recovery = ops->writable != NULL;
        r.pending = true;
        *request = r;
    }
    leave();
    return ok;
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

enum { MAX_RANGES = 3 + 6 * ECE_HEAD_PART_LIMIT, MAX_CHECKED_BYTES = 256 * 1024 };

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
    uint8_t *before, *removed, *expected, *actual;
} Plan;

static bool track(Plan *p, uint32_t address, unsigned size, unsigned first, unsigned length) {
    if (!size || address < 0x10000 || (address & 3) || (uint64_t)address + size > GUEST_VA_END ||
        first > size || length > size - first || p->count >= MAX_RANGES ||
        size > MAX_CHECKED_BYTES - p->bytes) return false;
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
    p->npc = p->bytes + 4;
    if (!track(p, r->morphs, MORPH_BYTES, 4, 4)) return false;
    unsigned value = r->target.index * SLIDER_STRIDE + 0x12C;
    p->shown = p->bytes + value;
    if (!track(p, r->sliders, r->slider_count * SLIDER_STRIDE, value, 4)) return false;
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
        if (form == HEAD || kind == 1 || n == ECE_NOSE_MAX_VERTICES) {
            if (p->head != set->count || form != HEAD || kind != 1 || n != ECE_NOSE_MAX_VERTICES ||
                l->source.without_nose || l->source.records != 124 ||
                l->source.down_index != 12 || l->source.up_index != 13) return false;
            p->head = i;
        }
        if (!m->extra && !m->extra_positions && l->source.without_nose) continue;
        p->extra[i] = p->bytes;
        if (!m->extra || m->extra_vertices != n || m->extra_capacity < n ||
            m->extra_capacity > MAX_TOTAL_VERTICES ||
            !track(p, m->extra_positions, m->extra_capacity * 12, 0, l->source.without_nose ? 0 : n * 12))
            return false;
        for (unsigned j = 0; j < i; ++j)
            if (m->extra == g->models[j].extra) return false;
        if (!l->source.without_nose &&
            (!track_record(e, p, l->down, n) || !track_record(e, p, l->up, n))) return false;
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
    bool ok = matches(e, &e->request.previous, true) && sample(e, p, out);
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
    if (memcmp(p->before + p->npc, &r->previous, 4) ||
        memcmp(p->before + p->shown, &r->previous, 4)) return false;
    memcpy(p->removed, p->before, p->bytes);
    memcpy(p->expected, p->before, p->bytes);
    memcpy(p->expected + p->npc, &r->chosen, 4);
    memcpy(p->expected + p->shown, &r->chosen, 4);
    const bool crossing = (r->previous < 0 && r->chosen > 0) || (r->previous > 0 && r->chosen < 0);
    for (unsigned i = 0; i < set->count; ++i) {
        const EceTriLease *l = &set->leases[i];
        if (!p->extra[i]) continue;
        float *final = (float *)(p->expected + p->extra[i]);
        float *removed = (float *)(p->removed + p->extra[i]);
        if (!ece_nose_preview(saved_bytes, p, l->down, l->up, l->part.vertices,
                              r->previous, r->chosen, final) ||
            (crossing && !ece_nose_preview(saved_bytes, p, l->down, l->up, l->part.vertices,
                                          r->previous, 0, removed))) return false;
    }
    /* Refuse silent scalar-only edits, including the stock deadband. */
    size_t head = p->extra[p->head];
    return memcmp(p->expected + head, p->before + head, set->leases[p->head].part.vertices * 12u) != 0;
}

/* This is an exact restore, never a second slider invocation or an
 * inverse morph. Validate ALL components before the first store.
 * 561180 writes the chosen NPC scalar before 87F6E0 writes the menu
 * scalar. The temporary zero on crossing exists only on the stack. */
static bool restore_locked(Edit *e, Plan *p) {
    if (!e->request.recovery || !e->ops.writable) return false;
    if (!memcmp(p->actual + p->npc, p->before + p->npc, 4) &&
        memcmp(p->actual + p->shown, p->before + p->shown, 4)) return false;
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
    return matches(e, &e->request.previous, true) && sample(e, p, p->actual) &&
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
    const float *expected = e->restored ? &e->request.previous : &e->request.chosen;
    return current(e, expected) && ece_geometry_current(&update.geometry) && live(e);
}

static bool adjust(Edit *e, const EceTriLeaseSet *set, Plan *p) {
    const EceNoseRequest *r = &e->request;
    if (!snapshot(e, p, p->before) || !predict(r, set, p) ||
        !current(e, &r->previous) || !ece_tri_lease_recheck(set) ||
        !snapshot(e, p, p->actual) || memcmp(p->before, p->actual, p->bytes) ||
        !matches(e, &r->previous, false) || !ece_tri_stock_current(e->cpu) || !live(e)) return false;

    /* Only stock applies the edit. Its blocking manager and resource
     * lookups must not run underneath the ordered CPU write locks. */
    uint32_t args[] = {0, r->target.index};
    memcpy(&args[0], &r->chosen, 4);
    const CPU saved = *e->cpu;
    e->cpu->r[1] = r->target.scope.menu;
    e->ran = true;
    rt_invoke(e->cpu, SET_SLIDER, 2, args);
    *e->cpu = saved;
    return postflight(e, set, p);
}

static bool inspect(void *ctx, const EceTriLeaseSet *set) {
    Edit *e = ctx;
    Plan p = {0};
    if (!live(e) || !plan(e, set, &p)) return false;
    p.before = calloc(4, p.bytes);
    if (!p.before) return false;
    p.removed = p.before + p.bytes;
    p.expected = p.removed + p.bytes;
    p.actual = p.expected + p.bytes;
    bool ok = adjust(e, set, &p);
    free(p.before);
    return ok;
}

static EceNoseEditResult run(Edit *e) {
    const EceNoseRequest *r = &e->request;
    const EceNoseTarget *t = &r->target;
    if (!isfinite(r->chosen) || !matches(e, &r->previous, false) || r->chosen < r->minimum ||
        r->chosen > r->maximum) return ECE_EDIT_REFUSED;
    if (r->chosen == r->previous) return ECE_EDIT_UNCHANGED;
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
