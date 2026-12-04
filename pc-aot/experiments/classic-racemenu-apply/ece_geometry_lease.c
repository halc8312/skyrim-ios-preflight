/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_geometry_lease.h"
#include "rt.h"

#include <string.h>

enum {
    FACE = 0x10bea8c, SHAPE = 0x1117e6c, DATA = 0x1118c0c,
    ENTRY = 0x10be8cc, MODEL = 0x10be8a8, HEAD = 0x10a2e84, EXTRA = 0x10be944,
    EXTRA_KEY = 0x1b1df24, EXTRA_LOCK = 0x1b9128c, MAX_EXTRAS = 128,
    PART_MODEL = 0x10a2f74, GET_PATH = 0x4f8ca0,
    NI_ASSIGN = 0x4b7a20, DELETE_THIS = 0xab5360,
    MANAGER_SLOT = 0x12e3538, MANAGER = 0x1b37a20, TABLE = MANAGER + 0x14,
    LOCK = MANAGER + 0x30, TRY_READ = 0xa4afc0, READ_END = 0xa4b0f0,
    TRY_WRITE = 0xa4b040, WRITE_END = 0xa4b100,
    SENTINEL = 0x125d418, CRC_TABLE = 0x110d240, MAX_CHAIN = 64,
    MAX_HELD = 1 + 5 * ECE_HEAD_PART_LIMIT
};

typedef struct { uint32_t object, table; } Reference;

static _Thread_local struct {
    EceGeometryLease *owner;
    CPU *cpu;
    const uint8_t *memory;
    EceNoseRead read;
    void *context;
    uint32_t face, list, count, selected[ECE_HEAD_PART_LIMIT], teb, sp, tid;
    Reference held[MAX_HELD];
    uint32_t locked[ECE_HEAD_PART_LIMIT];
    unsigned count_held, count_locked;
    bool busy, failed;
} scope;

static bool word(uint32_t address, uint32_t offset, uint32_t *value) {
    return address >= 0x10000 && !(address & 3) &&
           (uint64_t)address + offset + 4 <= GUEST_VA_END &&
           scope.read(scope.context, address + offset, value, 4);
}

static bool heap(uint32_t address, uint32_t length) {
    return !(address & 3) && address >= GUEST_HEAP_BASE &&
           (uint64_t)address + length <= GUEST_VA_END;
}

static bool same(uint32_t address, uint32_t offset, uint32_t expected) {
    uint32_t value;
    return word(address, offset, &value) && value == expected;
}

static bool stack(void) {
    CPU *c = scope.cpu;
    if (MEM != scope.memory || rt_current_cpu() != c || c->fs_base != scope.teb ||
        c->r[4] != scope.sp || (scope.sp & 3)) return false;
    uintptr_t slot = (uintptr_t)c->thread;
    if (slot >= GUEST_STACK_SLOTS || scope.teb != GUEST_TEB_BASE + slot * 0x2000) return false;
    uint32_t low = GUEST_STACK_BASE + (uint32_t)slot * GUEST_STACK_SIZE, high, scratch;
    return same(scope.teb, 0x18, scope.teb) && same(scope.teb, 8, low) &&
           word(scope.teb, 4, &high) && high <= low + GUEST_STACK_SIZE &&
           same(scope.teb, 0x24, scope.tid) && scope.sp >= low + 0x10000 && scope.sp <= high &&
           word(scope.sp - 4, 0, &scratch) && word(scope.sp - 0x100, 0, &scratch);
}

static bool shim(uint32_t slot, const char *name) {
    uint32_t target;
    return word(slot, 0, &target) && target >= GUEST_THUNK_BASE &&
           target == rt_import_opt("kernel32.dll", name);
}

static bool imports(void) {
    return shim(0x106b150, "InterlockedIncrement") && shim(0x106b154, "InterlockedDecrement") &&
           shim(0x106b14c, "InterlockedCompareExchange") && shim(0x106b20c, "GetCurrentThreadId") &&
           shim(0x106b148, "Sleep");
}

/* The temporary NiPointer lives below the caller's spilled ESP. No
 * persistent guest slot, stack address or engine allocator is needed. */
static void assign(uint32_t from, uint32_t to) {
    CPU *c = scope.cpu;
    const CPU saved = *c;
    c->r[4] -= 4;
    c->r[1] = c->r[4];
    M32(c->r[4]) = from;
    rt_invoke(c, NI_ASSIGN, 1, &to);
    *c = saved;
}

static uint32_t lock_call(uint32_t method, uint32_t lock) {
    CPU *c = scope.cpu;
    const CPU saved = *c;
    c->r[1] = lock;
    uint32_t result = rt_invoke(c, method, 0, NULL);
    *c = saved;
    return result;
}

static bool live(uint32_t address, uint32_t table, uint32_t *count) {
    /* AB5360 calls the deleting destructor in slot zero on last release. */
    uint32_t destructor;
    switch (table) {
        case FACE:  destructor = 0x5a8a60; break;
        case SHAPE: destructor = 0xc9e200; break;
        case DATA:  destructor = 0xac34d0; break;
        case ENTRY: destructor = 0x5a6140; break;
        case MODEL: destructor = 0x5a5e40; break;
        case EXTRA: destructor = 0x5a7820; break;
        default: return false;
    }
    return heap(address, 8) && same(address, 0, table) &&
           same(table, 0, destructor) && same(table, 4, DELETE_THIS) &&
           word(address, 4, count) && *count && *count < INT32_MAX;
}

static bool hold(uint32_t address, uint32_t table, bool acquire) {
    uint32_t refs;
    if (!live(address, table, &refs)) return false;
    if (!acquire) return refs >= 2;
    if (refs >= INT32_MAX - 2 || scope.count_held == MAX_HELD) return false;
    assign(0, address);
    scope.held[scope.count_held++] = (Reference){address, table};
    return true;
}

static void drop(void) {
    while (scope.count_held)
        assign(scope.held[--scope.count_held].object, 0);
    memset(&scope, 0, sizeof scope);
}

/* Stock 5A6230 reinterns this BGSHeadPart's BSFixedString. Accept only a
 * complete narrow string in that already-interned slot. */
static bool path_length(uint32_t address, unsigned *length) {
    *length = 0;
    if (!address) return true;
    uint32_t header;
    if (address < GUEST_HEAP_BASE + 4 || !word(address - 4, 0, &header)) return false;
    *length = header & 0xffffffu;
    if (*length > 259 || !heap(address, *length + 1)) return false;
    for (unsigned i = 0; i <= *length; ++i) {
        uint8_t ch;
        if (!scope.read(scope.context, address + i, &ch, 1) || (ch == 0) != (i == *length))
            return false;
    }
    return true;
}

/* 5A61D0, A4A570 and 5B1390 use the interned pointer as the key.
 * Probe only the bounded, complete collision chain while read-locked.
 * 5A6230 would also update the timestamp and mark the cache dirty. */
static bool entry_for(uint32_t path, uint32_t *result) {
    uint32_t capacity, buckets, hash = 0;
    if (!word(TABLE, 4, &capacity) || !capacity || capacity > 65536 || (capacity & (capacity - 1)) ||
        !same(TABLE, 0x10, SENTINEL) || !word(TABLE, 0x18, &buckets) || !heap(buckets, capacity * 12))
        return false;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t term, index = (hash ^ (path >> (i * 8))) & 0xffu;
        if (!word(CRC_TABLE, 4 * index, &term)) return false;
        hash = (hash >> 8) ^ term;
    }
    uint32_t bucket = buckets + 12 * (hash & (capacity - 1)), found = 0;
    for (unsigned visit = 0; visit < MAX_CHAIN; ++visit) {
        uint32_t key, next, value;
        if (bucket < buckets || bucket - buckets >= capacity * 12 || (bucket - buckets) % 12 ||
            !word(bucket, 0, &key) || !key || !word(bucket, 4, &value) || !value ||
            !word(bucket, 8, &next) || !next) return false;
        if (key == path) {
            if (found) return false;
            found = value;
        }
        if (next == SENTINEL) {
            *result = found;
            return found != 0;
        }
        bucket = next;
    }
    return false;
}

static bool array(uint32_t start, uint32_t count) {
    uint32_t ignored, size = count * 12;
    if (!count || count > UINT16_MAX || !heap(start, size)) return false;
    for (unsigned i = 0; i < size; i += 4096)
        if (!word(start, i, &ignored)) return false;
    return word(start, size - 4, &ignored);
}

/* AC1010 / AC10B0. Only the ordinary CPU array of XYZ floats is
 * understood here. A retained data object alone does not own a lock. */
static bool positions(const EceHeadPart *p, uint32_t tid, uint32_t *out) {
    uint32_t renderer, flags;
    return same(p->model_data, 0x30, tid ? 0x80000001u : 0) && same(p->model_data, 0x34, tid) &&
           word(p->model_data, 0x3c, &renderer) &&
           (!renderer || (heap(renderer, 16) && word(renderer, 0xc, &flags) && !(flags >> 24))) &&
           word(p->model_data, 0x20, out) && array(*out, p->vertices);
}

static bool scene(EceGeometryLease *next, bool acquire) {
    if (!hold(scope.face, FACE, acquire) ||
        !ece_head_layout(scope.read, scope.context, scope.face, scope.list, scope.count, &next->layout) ||
        !next->layout.count) return false;
    next->model_count = next->layout.count;
    unsigned participant = 0;
    for (unsigned i = 0; i < scope.count; ++i) {
        uint32_t part, path;
        unsigned length;
        if (!word(scope.list, i * 4, &part)) return false;
        if (acquire) scope.selected[i] = part;
        else if (part != scope.selected[i]) return false;
        if (!part) continue;
        if (!same(part, 0, HEAD) || !word(part, 0x20, &path) || !path_length(path, &length)) return false;
        if (!length) continue;
        if (!same(part, 0x1c, PART_MODEL) || !same(PART_MODEL, 0x10, GET_PATH)) return false;

        /* 5A4070 looks up a named shape and model even if the final
         * 5A5B70 call is skipped for lack of a TRI path. */
        EceGeometryModel *m;
        if (participant < next->layout.count && part == next->layout.parts[participant].part) {
            const EceHeadPart *p = &next->layout.parts[participant];
            m = &next->models[participant];
            m->geometry = p->geometry;
            if (!hold(m->geometry, SHAPE, acquire) || !hold(p->model_data, DATA, acquire) ||
                !positions(p, 0, &m->positions)) return false;
            ++participant;
        } else {
            uint32_t name, tri;
            if (next->model_count == ECE_HEAD_PART_LIMIT || !word(part, 0x7c, &tri) ||
                !path_length(tri, &length) || length || !word(part, 0x94, &name)) return false;
            m = &next->models[next->model_count++];
            if (!ece_head_geometry(scope.read, scope.context, scope.face, name, &m->geometry) ||
                !hold(m->geometry, SHAPE, acquire)) return false;
        }
        m->part = part;
        m->path = path;
    }
    return participant == next->layout.count;
}

/* 5A73B0 initializes the FOD key. 5A7650 allocates (+10) XYZs and
 * copies (+14) ordinary vertices. 5A73A0 returns the member at +C. */
static bool extra_storage(EceGeometryModel *m, uint16_t vertices) {
    return same(EXTRA_KEY, 0, m->extra_key) && same(m->extra_key, 0, 0x00444f46) &&
           (!m->extra || (same(m->extra, 8, m->extra_key) &&
            word(m->extra, 0x14, &m->extra_vertices) && m->extra_vertices == vertices &&
            word(m->extra, 0x10, &m->extra_capacity) && m->extra_capacity >= vertices &&
            word(m->extra, 0xc, &m->extra_positions) && array(m->extra_positions, m->extra_capacity)));
}

/* AB45F0 uses signed pointer order and AC2790 returns the name slot.
 * A full check of the small array proves agreement with binary search
 * for both a unique hit and genuine absence. */
static bool extras(EceGeometryLease *next, bool acquire) {
    uint32_t key;
    unsigned length;
    if (!word(EXTRA_KEY, 0, &key) || !path_length(key, &length) || length != 3) return false;
    for (unsigned i = 0; i < next->layout.count; ++i) {
        EceGeometryModel *m = &next->models[i];
        uint32_t list, sizes, previous = 0;
        if (!word(m->geometry, 0x10, &list) || !word(m->geometry, 0x14, &sizes)) return false;
        unsigned count = sizes & 0xffff, capacity = sizes >> 16;
        if (count > capacity || capacity > MAX_EXTRAS ||
            (capacity ? !heap(list, capacity * 4) : list != 0)) return false;
        m->extra_key = key;
        for (unsigned j = 0; j < count; ++j) {
            uint32_t item, name;
            if (!word(list, 4 * j, &item) || !heap(item, 12) || !word(item, 8, &name) ||
                !heap(name, 1) || (j && (int32_t)previous >= (int32_t)name)) return false;
            previous = name;
            if (name == key) m->extra = item;
        }
        if ((m->extra && !hold(m->extra, EXTRA, acquire)) ||
            !extra_storage(m, next->layout.parts[i].vertices)) return false;
    }
    return true;
}

static bool disjoint(const EceGeometryLease *next) {
    struct { uint32_t begin, end; } ranges[2 * ECE_HEAD_PART_LIMIT];
    unsigned count = 0;
    for (unsigned i = 0; i < next->layout.count; ++i) {
        const EceGeometryModel *m = &next->models[i];
        ranges[count].begin = m->positions;
        ranges[count++].end = m->positions + 12u * next->layout.parts[i].vertices;
        if (m->extra) {
            ranges[count].begin = m->extra_positions;
            ranges[count++].end = m->extra_positions + 12u * m->extra_capacity;
        }
    }
    for (unsigned i = 0; i < count; ++i)
        for (unsigned j = 0; j < i; ++j)
            if (ranges[i].begin < ranges[j].end && ranges[j].begin < ranges[i].end) return false;
    return true;
}

static bool cached(EceGeometryLease *next, bool acquire) {
    for (unsigned i = 0; i < next->model_count; ++i) {
        EceGeometryModel *m = &next->models[i];
        uint32_t owners;
        if (!entry_for(m->path, &m->entry) || !hold(m->entry, ENTRY, acquire) ||
            !word(m->entry, 8, &m->model) || !hold(m->model, MODEL, acquire) ||
            !word(m->model, 8, &m->payload) || !heap(m->payload, 0x14) ||
            !word(m->payload, 0, &owners) || !owners || owners >= INT32_MAX ||
            !word(m->payload, 0x10, &m->linked_tri)) return false;
        for (unsigned j = 0; j < i; ++j) {
            const EceGeometryModel *other = &next->models[j];
            if (m->geometry == other->geometry || m->payload == other->payload) return false;
        }
    }
    return true;
}

static bool begin_read(uint32_t lock) {
    return same(lock, 0, 0) && same(lock, 4, 0) && (uint8_t)lock_call(TRY_READ, lock);
}

static bool capture(EceGeometryLease *next, bool acquire) {
    /* Never nest the extra-data, model-map or CPU geometry locks. */
    if (!stack() || !imports() || !same(MANAGER_SLOT, 0, MANAGER) ||
        !scene(next, acquire) || !begin_read(EXTRA_LOCK)) return false;
    bool ok = extras(next, acquire);
    lock_call(READ_END, EXTRA_LOCK);
    if (!ok || !disjoint(next) || !begin_read(LOCK)) return false;
    ok = cached(next, acquire);
    lock_call(READ_END, LOCK);
    return ok && same(MANAGER_SLOT, 0, MANAGER);
}

static bool matches(const EceGeometryLease *lease) {
    EceGeometryLease now = {0};
    if (!capture(&now, false) || lease->layout.count != now.layout.count ||
        lease->model_count != now.model_count) return false;
    for (unsigned i = 0; i < now.layout.count; ++i) {
        const EceHeadPart *a = &lease->layout.parts[i], *b = &now.layout.parts[i];
        if (a->part != b->part || a->geometry != b->geometry || a->model_data != b->model_data ||
            a->tri_path != b->tri_path || a->vertices != b->vertices) return false;
    }
    return !memcmp(lease->models, now.models, now.model_count * sizeof now.models[0]);
}

bool ece_geometry_acquire(EceGeometryLease *lease, CPU *cpu, uint32_t face, uint32_t list,
                          uint32_t count, EceNoseRead read, void *context) {
    if (!lease || !MEM || !cpu || rt_current_cpu() != cpu || !read || !count || count > ECE_HEAD_PART_LIMIT ||
        scope.owner || lease->model_count || lease->layout.count) return false;
    scope.owner = lease;
    scope.busy = true;
    scope.cpu = cpu;
    scope.memory = MEM;
    scope.teb = cpu->fs_base;
    scope.sp = cpu->r[4];
    scope.read = read;
    scope.context = context;
    scope.face = face;
    scope.list = list;
    scope.count = count;
    EceGeometryLease selected = {0};
    if (!word(scope.teb, 0x24, &scope.tid) || !scope.tid ||
        !capture(&selected, true) || !matches(&selected)) {
        drop();
        return false;
    }
    *lease = selected;
    scope.busy = false;
    return true;
}

bool ece_geometry_current(const EceGeometryLease *lease) {
    if (!lease || scope.owner != lease || scope.busy || scope.failed || scope.count_locked) return false;
    scope.busy = true;
    scope.failed = !matches(lease);
    scope.busy = false;
    return !scope.failed;
}

static void unlock_all(void) {
    while (scope.count_locked)
        lock_call(WRITE_END, scope.locked[--scope.count_locked]);
}

bool ece_geometry_lock(EceGeometryLease *lease) {
    if (!ece_geometry_current(lease)) return false;
    scope.busy = true;
    unsigned count = lease->layout.count;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t lock = lease->layout.parts[i].model_data + 0x30;
        unsigned j = i;
        while (j && scope.locked[j - 1] > lock) {
            scope.locked[j] = scope.locked[j - 1];
            --j;
        }
        scope.locked[j] = lock;
    }
    bool ok = true;
    for (unsigned i = 0; ok && i < count; ++i) {
        uint32_t lock = scope.locked[i];
        ok = same(lock, 0, 0) && same(lock, 4, 0) && (uint8_t)lock_call(TRY_WRITE, lock);
        if (ok) ++scope.count_locked;
    }
    for (unsigned i = 0; ok && i < count; ++i) {
        const EceHeadPart *p = &lease->layout.parts[i];
        EceGeometryModel m = lease->models[i];
        uint32_t start, vertices;
        ok = same(p->geometry, 0xb0, p->model_data) && word(p->model_data, 8, &vertices) &&
             (uint16_t)vertices == p->vertices && positions(p, scope.tid, &start) &&
             start == m.positions && extra_storage(&m, p->vertices) &&
             m.extra_positions == lease->models[i].extra_positions &&
             m.extra_capacity == lease->models[i].extra_capacity;
    }
    if (!ok) {
        unlock_all();
        scope.failed = true;
    }
    scope.busy = false;
    return ok;
}

bool ece_geometry_unlock(EceGeometryLease *lease) {
    if (!lease || scope.owner != lease || !scope.count_locked || scope.busy) return false;
    scope.busy = true;
    bool safe = stack();
    for (unsigned i = 0; safe && i < scope.count_locked; ++i)
        safe = same(scope.locked[i], 0, 0x80000001u) && same(scope.locked[i], 4, scope.tid);
    if (safe) unlock_all();
    else scope.failed = true;
    scope.busy = false;
    return safe;
}

bool ece_geometry_release(EceGeometryLease *lease) {
    if (!lease || scope.owner != lease || scope.busy) return false;
    if (scope.count_locked && !ece_geometry_unlock(lease)) return false;
    scope.busy = true;
    bool safe = stack() && imports();
    for (unsigned i = 0; i < scope.count_held && safe; ++i) {
        const Reference *r = &scope.held[i];
        uint32_t refs;
        safe = live(r->object, r->table, &refs);
    }
    if (!safe) {
        scope.failed = true;
        scope.busy = false;
        return false;
    }
    drop();
    memset(lease, 0, sizeof *lease);
    return true;
}

#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
#include "ece_head_capture.h"
#endif
