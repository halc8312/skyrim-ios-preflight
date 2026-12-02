/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_edit.h"
#include "ece_geometry_lease.h"
#include "ece_nose_preview.h"
#include "ece_tri_lease_stock.h"
#include "mod_ece_slot.h"
#include "mod_ece_tri_host.h"
#include "rt.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    PLAYER = 0x1B2E8E4, PLAYER_TABLE = 0x10D201C, GET_FACE = 0x731590,
    MENU_TABLE = 0x10E7404, NORD = 0x13746, HEAD = 0x51623,
    NAME = 0x1B18B94, SET_SLIDER = 0x87F6E0, GET_BASE = 0x44D240,
    NPC_TABLE = 0x10A5964, MARK_NPC = 0x55B970, SAVE_SERVICE = 0x1B2E38C, TLS_INDEX = 0x1BBEB54,
    HAS_OVERRIDE = 0x5681C0, OVERRIDE_LIST = 0x568280, OVERRIDE_COUNT = 0x5682F0,
    ROW_STRIDE = 20, SLIDER_STRIDE = 0x134, MAX_TOTAL_VERTICES = 4096
};

/* Keep release state alive if an invariant fails during cleanup. */
static _Thread_local struct {
    EceGeometryLease geometry;
    bool busy, interrupted, blocked;
} update;

typedef struct {
    CPU *cpu;
    EceNoseOwnerOps ops;
    void *context;
    EceNoseRequest request;
    bool ran, failed_release, failed_unlock;
} Edit;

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

/* Always dereference the owner's fresh selection. No saved guest pointer
 * is used as a live reference between prepare and finish. */
static bool capture(const Edit *e, EceNoseRequest *r) {
    if (!e->ops.current(e->context, &r->target)) return false;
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
        !word(e, rows, row * ROW_STRIDE + 0xC, &n) || t->index >= n ||
        !word(e, rows, row * ROW_STRIDE + 4, &table) || table < 0x10000 ||
        (uint64_t)table + (uint64_t)t->index * SLIDER_STRIDE + SLIDER_STRIDE > GUEST_VA_END)
        return false;
    r->descriptor = table + t->index * SLIDER_STRIDE;
    const uint32_t d = r->descriptor;
    float shown;
    if (!word(e, NAME, 0, &label) || !label || !equals(e, d, 0x18, label) ||
        !equals(e, d, 0x14, 2) || !equals(e, d, 0x120, 1) ||
        !word(e, s->base, 0x15C, &r->morphs) ||
        !field(e, r->morphs, 4, &r->previous, 4) || !field(e, d, 0x12C, &shown, 4) ||
        !field(e, d, 0, &r->minimum, 4) || !field(e, d, 4, &r->maximum, 4) ||
        !isfinite(shown) || memcmp(&shown, &r->previous, 4) ||
        !(r->minimum >= -1 && r->maximum <= 1 && r->minimum < r->maximum) ||
        shown < r->minimum || shown > r->maximum ||
        !field(e, t->list, 0, r->parts, 4 * t->count)) return false;
    return change_ready(e, r) && !update.interrupted;
}

static bool matches(const Edit *e, float expected) {
    EceNoseRequest now = {0};
    if (!capture(e, &now)) return false;
    const EceNoseRequest *old = &e->request;
    const EceNoseTarget *a = &old->target, *b = &now.target;
    return a->scope.profile_generation == b->scope.profile_generation &&
           a->scope.menu_generation == b->scope.menu_generation && a->scope.menu == b->scope.menu &&
           a->scope.actor == b->scope.actor && a->scope.base == b->scope.base &&
           a->face == b->face && a->list == b->list && a->count == b->count && a->index == b->index &&
           a->down == b->down && a->up == b->up && old->race == now.race &&
           old->descriptor == now.descriptor && old->morphs == now.morphs &&
           old->save_service == now.save_service && old->change_map == now.change_map &&
           old->teb == now.teb && old->thread_data == now.thread_data &&
           old->minimum == now.minimum && old->maximum == now.maximum &&
           !memcmp(old->parts, now.parts, 4 * b->count) && !memcmp(&now.previous, &expected, 4);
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

static bool current(Edit *e, float expected) {
    const EceNoseTarget *t = &e->request.target;
    const uint32_t actor = t->scope.actor, base = t->scope.base;
    if (!matches(e, expected) || !ece_tri_stock_current(e->cpu) ||
        query(e, GET_BASE, actor, NULL) != base || query(e, GET_FACE, actor, NULL) != t->face) return false;
    /* Classic uses NPC overrides when selected. The default part list
     * by itself cannot prove what the next stock visitor will use. */
    if ((uint8_t)query(e, HAS_OVERRIDE, base, NULL)) {
        if (query(e, OVERRIDE_LIST, 0, &base) != t->list ||
            query(e, OVERRIDE_COUNT, 0, &base) != t->count) return false;
    } else if (!equals(e, base, 0x14C, t->list) || !byte(e, base, 0x150, 255, (uint8_t)t->count)) {
        return false;
    }
    return matches(e, expected) && stock_names(e) && ece_tri_stock_current(e->cpu);
}

static bool enter(void) {
    if (update.busy) { update.interrupted = true; return false; }
    if (update.blocked) return false;
    update.busy = true;
    update.interrupted = false;
    return true;
}

bool ece_nose_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                           const char *slot, size_t length) {
    CPU *cpu = rt_current_cpu();
    if (!request || request->pending || !cpu || !ops || !ops->read || !ops->current || !enter()) return false;
    Edit e = {.cpu = cpu, .ops = *ops, .context = context};
    EceNoseRequest r = {0};
    const bool ok = skyrim_ece_slot_stock_nose_height(slot, length, &r.chosen) == SKYRIM_ECE_SLOT_OK &&
                    capture(&e, &r) && r.chosen >= r.minimum && r.chosen <= r.maximum &&
                    rt_current_cpu() == cpu;
    if (ok) { r.owner = cpu; r.pending = true; *request = r; }
    update.busy = false;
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

static unsigned plan(Edit *e, const EceTriLeaseSet *set, unsigned *head, size_t *offset) {
    const EceGeometryLease *g = &update.geometry;
    if (!set->count || set->count != g->layout.count || g->model_count < set->count) return 0;
    unsigned total = 0;
    *head = set->count;
    for (unsigned i = 0; i < set->count; ++i) {
        const EceTriLease *l = &set->leases[i];
        const EceGeometryModel *m = &g->models[i];
        const unsigned n = l->part.vertices;
        uint32_t form, kind;
        if (!word(e, l->part.part, 0xC, &form) || !word(e, l->part.part, 0x3C, &kind) ||
            m->part != l->part.part || m->geometry != l->part.geometry ||
            m->linked_tri != l->tri || n > MAX_TOTAL_VERTICES - total) return 0;
        if (form == HEAD || kind == 1 || n == ECE_NOSE_MAX_VERTICES) {
            if (*head != set->count || form != HEAD || kind != 1 || n != ECE_NOSE_MAX_VERTICES ||
                l->source.without_nose || l->source.records != 124 ||
                l->source.down_index != 12 || l->source.up_index != 13) return 0;
            *head = i;
        }
        offset[i] = total * 3;
        if (!m->extra && !m->extra_positions && l->source.without_nose) continue;
        if (!m->extra || !m->extra_positions || m->extra_vertices != n || m->extra_capacity < n ||
            (uint64_t)m->extra_positions + 12 * n > GUEST_VA_END) return 0;
        for (unsigned j = 0; j < i; ++j) {
            const EceGeometryModel *prev = &g->models[j];
            if (m->extra == prev->extra ||
                (prev->extra_positions && m->extra_positions < prev->extra_positions + prev->extra_vertices * 12 &&
                 prev->extra_positions < m->extra_positions + n * 12)) return 0;
        }
        total += n;
    }
    return *head == set->count ? 0 : total;
}

/* No resource lookup, allocation, game callback or disk access while
 * holding the CPU data locks. Only transfer the bounded position arrays. */
static bool snapshot(Edit *e, const size_t *offset, float *positions) {
    EceGeometryLease *g = &update.geometry;
    if (!ece_geometry_lock(g)) return false;
    bool ok = true;
    for (unsigned i = 0; i < g->layout.count && ok; ++i) {
        uint32_t address = g->models[i].extra_positions;
        if (address)
            ok = field(e, address, 0, positions + offset[i], g->layout.parts[i].vertices * 12u);
    }
    if (!ece_geometry_unlock(g)) {
        e->failed_unlock = true;
        return false;
    }
    return ok;
}

static bool adjust(Edit *e, const EceTriLeaseSet *set, unsigned head, const size_t *offset,
                   float *before, float *expected, float *actual, size_t bytes) {
    const EceNoseRequest *r = &e->request;
    if (!snapshot(e, offset, before)) return false;
    memcpy(expected, before, bytes);
    for (unsigned i = 0; i < set->count; ++i) {
        const EceTriLease *l = &set->leases[i];
        if (update.geometry.models[i].extra_positions &&
            !ece_nose_preview(e->ops.read, e->context, l->down, l->up, l->part.vertices,
                              r->previous, r->chosen, expected + offset[i])) return false;
    }
    /* Refuse silent, scalar-only edits, including the stock deadband.
     * An accessory may legitimately have no moving vertex. */
    if (!memcmp(expected + offset[head], before + offset[head], set->leases[head].part.vertices * 12u) ||
        !current(e, r->previous) || !ece_tri_lease_recheck(set) ||
        !snapshot(e, offset, actual) || memcmp(before, actual, bytes) ||
        !matches(e, r->previous) || !ece_tri_stock_current(e->cpu) || update.interrupted) return false;

    /* Only stock changes the character. Do not run its resource and
     * manager lookups underneath any of our write locks. A subsequent
     * partial write or contention is an unconfirmed edit, never a safe
     * refusal, and must not be retried or inverted automatically. */
    uint32_t args[] = {0, r->target.index};
    memcpy(&args[0], &r->chosen, 4);
    const CPU saved = *e->cpu;
    e->cpu->r[1] = r->target.scope.menu;
    e->ran = true;
    rt_invoke(e->cpu, SET_SLIDER, 2, args);
    *e->cpu = saved;
    return current(e, r->chosen) &&
           snapshot(e, offset, actual) && !memcmp(actual, expected, bytes) && !update.interrupted;
}

static bool inspect(void *ctx, const EceTriLeaseSet *set) {
    Edit *e = ctx;
    unsigned head;
    size_t offset[ECE_HEAD_PART_LIMIT];
    const size_t n = plan(e, set, &head, offset) * 3u;
    if (!n || update.interrupted) return false;
    const size_t bytes = n * sizeof(float);
    float *data = malloc(bytes * 3);
    if (!data) return false;
    bool ok = adjust(e, set, head, offset, data, data + n, data + n * 2, bytes);
    free(data);
    return ok;
}

static EceNoseEditResult run(Edit *e) {
    const EceNoseRequest *r = &e->request;
    const EceNoseTarget *t = &r->target;
    if (!isfinite(r->chosen) || !matches(e, r->previous) || r->chosen < r->minimum ||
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
    if (e->failed_unlock || !ece_geometry_release(&update.geometry) || e->failed_release) {
        update.blocked = true;
        return ECE_EDIT_CLEANUP_FAILED;
    }
    if (!e->ran) return ECE_EDIT_REFUSED;
    return ok && !update.interrupted ? ECE_EDIT_VERIFIED : ECE_EDIT_UNCONFIRMED;
}

EceNoseEditResult ece_nose_edit_finish(EceNoseRequest *request, bool confirm, struct CPU *cpu,
                                      const EceNoseOwnerOps *ops, void *ctx) {
    if (!request || !request->pending) return ECE_EDIT_REFUSED;
    EceNoseRequest saved = *request;
    *request = (EceNoseRequest){0};
    if (!confirm) return ECE_EDIT_CANCELLED;
    if (!cpu || cpu != saved.owner || rt_current_cpu() != cpu ||
        !ops || !ops->read || !ops->current || !enter())
        return ECE_EDIT_REFUSED;
    Edit e = {.cpu = cpu, .ops = *ops, .context = ctx, .request = saved};
    EceNoseEditResult result = run(&e);
    update.busy = false;
    return result;
}
