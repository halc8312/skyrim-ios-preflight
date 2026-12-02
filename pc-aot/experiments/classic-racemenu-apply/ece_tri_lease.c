/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_tri_lease.h"
#include <string.h>

enum {
    FIRST = 0x10000, FEMALE_HEAD = 0x51623, TRI_VTABLE = 0x10BE9D4,
    /* Stock path buffer is 260 bytes. Leave room for "meshes/" and NUL. */
    PATH_BYTES = 253, MAX_ORDINARY = 0xB0, RECORD_BYTES = 36
};

typedef struct {
    char path[PATH_BYTES];
    uint32_t form, type, table, order, records;
} Identity;

typedef struct {
    const EceHeadLayout *layout;
    EceTriLeaseOps ops;
    void *context;
    uint32_t down, up;
    unsigned count;
    EceTriLeaseSet set;
    Identity selected[ECE_HEAD_PART_LIMIT];
    uint32_t held[ECE_HEAD_PART_LIMIT];
    bool inspect, failed;
} Visit;

/* A callback must not release, nest or prolong the owning visit. */
static _Thread_local Visit *active;

static bool get(const Visit *v, uint32_t address, uint32_t offset, uint8_t *out, unsigned size) {
    return address >= FIRST && (uint64_t)address + offset + size <= UINT64_C(0x100000000) &&
           v->ops.read(v->context, address + offset, out, size);
}

static bool word(const Visit *v, uint32_t address, unsigned offset, uint32_t *out) {
    uint8_t bytes[4];
    if ((address & 3) || !get(v, address, offset, bytes, sizeof bytes)) return false;
    *out = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
    return true;
}

/* -1 is unreadable, never negative evidence that a name is absent. */
static int named(const Visit *v, uint32_t address, const char *name) {
    for (unsigned i = 0;; ++i) {
        uint8_t byte;
        if (!get(v, address, i, &byte, 1)) return -1;
        if (byte != (unsigned char)name[i]) return 0;
        if (!byte) return 1;
    }
}

static bool path_text(const Visit *v, uint32_t address, char out[PATH_BYTES]) {
    unsigned start = 0;
    for (unsigned i = 0; i < PATH_BYTES; ++i) {
        uint8_t c;
        if (!get(v, address, i, &c, 1)) return false;
        out[i] = (char)c;
        if (!c || c == '/' || c == '\\') {
            if (i == start || out[i - 1] == '.' || out[i - 1] == ' ') return false;
            if (!c) return i - start > 4 && out[i - 4] == '.' &&
                           (out[i - 3] | 32) == 't' && (out[i - 2] | 32) == 'r' && (out[i - 1] | 32) == 'i';
            start = i + 1;
        } else if (c < 32 || c >= 127 || strchr(":*?\"<>|", c)) return false;
    }
    return false;
}

static bool live_part(const Visit *v, const EceHeadPart *p, Identity *id) {
    uint8_t kind;
    uint32_t n;
    return p->vertices && get(v, p->part, 0x12, &kind, 1) && kind == 0x0C &&
           word(v, p->part, 0x0C, &id->form) && id->form && word(v, p->part, 0x3C, &id->type) &&
           word(v, p->part, 0x7C, &n) && n == p->tri_path && path_text(v, n, id->path) &&
           word(v, p->geometry, 0xB0, &n) && n == p->model_data &&
           word(v, p->model_data, 8, &n) && (uint16_t)n == p->vertices;
}

/* Classic f_5A7570 compares interned names in byte-index order. Admit
 * only full permutations of ordinary records. Its f_AEE130 helper does
 * not itself bound the index by the array count. No extended records,
 * incomplete lists, out-of-range indices or aliases establish absence. */
static bool records(const Visit *v, EceTriLease *l, Identity *id) {
    const EceTriSource *src = &l->source;
    uint32_t flags, count, ordinary, extra;
    if (!src->records || src->records > MAX_ORDINARY ||
        !word(v, l->tri, 0x40, &flags) || !word(v, l->tri, 0x48, &count) || count != src->records ||
        !word(v, l->tri, 8, &id->table) || !word(v, id->table, 8, &ordinary) || ordinary != count ||
        !word(v, id->table, 0x14, &extra) || extra ||
        !word(v, id->table, 0, &id->records) || id->records < FIRST ||
        (uint64_t)id->records + count * RECORD_BYTES > UINT64_C(0x100000000)) return false;
    if (flags & UINT32_C(0x80000000)) {
        if (count > 4) return false;
        id->order = l->tri + 0x44;
    } else if (!word(v, l->tri, 0x44, &id->order)) return false;
    if (src->without_nose) {
        if (id->form == FEMALE_HEAD || id->type == 1 || id->type > 6 || src->down_index || src->up_index)
            return false;
    } else if (src->down_index >= count || src->up_index >= count || src->down_index == src->up_index) {
        return false;
    }
    bool seen[MAX_ORDINARY] = {0};
    for (unsigned i = 0; i < count; ++i) {
        uint8_t index;
        if (!get(v, id->order, i, &index, 1) || index >= count || seen[index]) return false;
        seen[index] = true;
        const uint32_t record = id->records + index * RECORD_BYTES;
        uint32_t name;
        uint8_t first;
        if (!word(v, record, 0, &name) || !get(v, name, 0, &first, 1) || !first) return false;
        if (!src->without_nose && index == src->down_index) {
            if (name != v->down) return false;
            l->down = record;
        } else if (!src->without_nose && index == src->up_index) {
            if (name != v->up) return false;
            l->up = record;
        } else if (named(v, name, "NoseDown") != 0 || named(v, name, "NoseUp") != 0) return false;
    }
    return true;
}

static bool same_part(const EceHeadPart *a, const EceHeadPart *b) {
    return a->part == b->part && a->geometry == b->geometry && a->model_data == b->model_data &&
           a->vertices == b->vertices && a->tri_path == b->tri_path;
}

static bool same_selection(const Visit *v, unsigned index, Identity *id) {
    const EceHeadPart *part = &v->set.leases[index].part;
    const Identity *selected = &v->selected[index];
    return v->set.count == v->layout->count && same_part(part, &v->layout->parts[index]) &&
           live_part(v, part, id) && selected->form == id->form && selected->type == id->type &&
           !strcmp(selected->path, id->path);
}

static bool check(Visit *v, unsigned index, bool initial) {
    EceTriLease *old = &v->set.leases[index];
    EceTriLease live = {.part = old->part, .entry = old->entry};
    Identity id = {0}, *before = &v->selected[index];
    uint32_t n;
    if (v->failed || live.entry != v->held[index] || !same_selection(v, index, &id) ||
        !word(v, live.entry, 0, &n) || !n || n > INT32_MAX ||
        !word(v, live.entry, 0x2C, &live.tri) || !word(v, live.tri, 0, &n) || n != TRI_VTABLE ||
        !word(v, live.tri, 4, &n) || !n || n > INT32_MAX ||
        !v->ops.source(v->context, &live.part, live.entry, live.tri, &live.source) ||
        !live.source.generation || live.source.vertices != live.part.vertices ||
        !records(v, &live, &id)) return false;
    if (initial) {
        *before = id;
        *old = live;
        return true;
    }
    return before->table == id.table && before->order == id.order && before->records == id.records &&
           old->source.generation == live.source.generation && old->source.records == live.source.records &&
           old->source.without_nose == live.source.without_nose &&
           old->tri == live.tri && old->down == live.down && old->up == live.up;
}

static bool check_all(Visit *v) {
    if (v->set.count != v->count || named(v, v->down, "NoseDown") != 1 || named(v, v->up, "NoseUp") != 1)
        return false;
    for (unsigned i = 0; i < v->count; ++i)
        if (!check(v, i, false)) return false;
    return !v->failed;
}

bool ece_tri_lease_recheck(const EceTriLeaseSet *set) {
    Visit *v = active;
    if (!v) return false;
    if (!v->inspect || set != &v->set || v->failed) {
        v->failed = true;
        return false;
    }
    v->inspect = false;
    if (!check_all(v)) v->failed = true;
    v->inspect = true;
    return !v->failed;
}

bool ece_tri_lease_visit(const EceHeadLayout *layout, uint32_t down_name, uint32_t up_name,
                         const EceTriLeaseOps *ops, void *context, EceTriInspect inspect, void *user) {
    if (active) {
        active->failed = true;
        return false;
    }
    if (!layout || !layout->count || layout->count > ECE_HEAD_PART_LIMIT || !inspect ||
        !ops || !ops->read || !ops->lookup || !ops->release || !ops->source) return false;
    Visit v = {.layout = layout, .ops = *ops, .context = context, .down = down_name, .up = up_name,
               .count = layout->count, .set.count = layout->count};
    active = &v;
    bool ok = false;
    unsigned held = 0;
    if (named(&v, down_name, "NoseDown") != 1 || named(&v, up_name, "NoseUp") != 1) goto done;
    for (unsigned i = 0; i < v.set.count; ++i) {
        EceHeadPart p = layout->parts[i];
        if (!live_part(&v, &p, &v.selected[i])) goto done;
        for (unsigned j = 0; j < i; ++j)
            if (p.part == v.set.leases[j].part.part || p.geometry == v.set.leases[j].part.geometry) goto done;
        v.set.leases[i].part = p;
    }
    while (!v.failed && held < v.set.count) {
        EceTriLease *l = &v.set.leases[held];
        Identity id;
        if (!same_selection(&v, held, &id) || v.failed) goto done;
        l->entry = v.ops.lookup(context, l->part.tri_path, l->part.vertices);
        if (!l->entry) goto done;
        v.held[held++] = l->entry;
        if (!check(&v, held - 1, true)) goto done;
    }
    if (v.failed || !check_all(&v)) goto done;
    v.inspect = true;
    ok = inspect(user, &v.set);
    v.inspect = false;
    if (ok && !v.failed) ok = check_all(&v);
done:
    while (held) v.ops.release(context, v.held[--held]);
    active = NULL;
    return ok && !v.failed;
}
