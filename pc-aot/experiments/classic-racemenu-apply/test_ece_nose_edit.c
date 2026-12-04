/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_edit.h"
#include "ece_nose_preview.h"
#include "ece_geometry_lease.h"
#include "ece_tri_lease_stock.h"
#include "mod_ece_tri_host.h"
#include "rt.h"
#ifdef ECE_TEST_STOCK
#include "funcs_exe.h"
#include "lift_prelude.h"
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PLAYER = 0x1B2E8E4, LABEL = 0x1B18B94, VTABLE = 0x10D201C, GET_FACE = 0x731590,
    ACTOR = 0x20000, BASE = 0x21000, FACE = 0x22000, RACE = 0x23000, MENU = 0x24000,
    ROWS = 0x25000, ROW = ROWS + 20, SLIDERS = 0x26000, INDEX = 2, DESC = SLIDERS + INDEX * 0x134,
    MORPHS = 0x27000, LIST = 0x28000, ALTERNATE = 0x29000, MANAGER = 0x2A000,
    DOWN = 0x2B000, UP = 0x2B020, OTHER = 0x2B040, HEIGHT = 0x2B060,
    DOWN_LITERAL = 0x2B080, UP_LITERAL = 0x2B090,
    TEB = 0x2C000, TLS_SLOTS = 0x2C100, THREAD_DATA = 0x2C200, SAVES = 0x2D000, CHANGES = 0x2E000,
    SAVE_SERVICE = 0x1B2E38C, TLS_INDEX = 0x1BBEB54, NPC_VTABLE = 0x10A5964, EXTENT = 0x1C00000,
    START = 0x30000, STRIDE = 0x10000, PART = 0, SHAPE = 0x100, DATA = 0x200,
    PATH = 0x300, ENTRY = 0x400, TRI = 0x500, TABLE = 0x600, ORDER = 0x700,
    EXTRA = 0x800, RECORDS = 0x1000, PACKED = 0x3000, POSITIONS = 0x8000, XYZ = 0xC000,
    HEAD = 0, MOUTH, BROWS, PARTS, END = START + PARTS * STRIDE, STACK = END + 0x10000
};

typedef enum {
    VALID, NO_OWNER, NO_GEOMETRY, NO_STOCK, NO_LOOKUP, NO_SOURCE, STALE_SOURCE,
    UNKNOWN_MOUTH, PARTIAL_MOUTH, WRONG_COUNT, WRONG_TRI, NO_EXTRA, SHORT_EXTRA,
    ALIAS_EXTRA, STALE_GEOMETRY, NO_LOCK, READ_FAILED, DRIFT, OTHER_BASE, OTHER_FACE, OTHER_LIST, OTHER_COUNT,
    OWNER_CHANGED, LATE_SUPPRESSED, NOT_WRITABLE, ALIASED_CPU, REENTRY, NO_MOUTH_EXTRA,
    POST_OWNER, POST_SUPPRESSED, POST_LIST, POST_SCALAR, POST_SLIDER, POST_BROWS, POST_MOUTH,
    POST_LOCK, POST_SOURCE, END_INVALID, END_BUSY, RELEASE_FAILED, UNLOCK_FAILED,
    POST_GEOMETRY, POST_READ, POST_DENIED, POST_OPTION, POST_PRESET, POST_OTHER_SLIDER,
    POST_POSITIONS, POST_APPENDED, POST_DELTA, POST_INTERLEAVE, POST_REVERSED, NO_WRITER,
    PARTIAL_BROWS, REMOVED_BROWS, PARTIAL_SCALAR, STORES_ONLY, ZERO_BITS, POST_RESTORE_READ
} Fault;

static const SkyrimEcePartInfo info[PARTS] = {
    {996, 124, 13, 12}, {141, 27, SKYRIM_ECE_MORPH_ABSENT, SKYRIM_ECE_MORPH_ABSENT}, {102, 89, 13, 12}
};
#define SLOT "# CharacterMakingExtender face data\n# character race: Nord\n" \
             "# version: 2.0\n# 'uniqueID, value' pair\n12, "
static const char positive[] = SLOT "0.75\n";
static const char negative[] = SLOT "-0.75\n";
static const char zero[] = SLOT "0\n";

uint8_t *MEM;
static CPU owner, stranger, *running;
static EceNoseTarget target;
static EceGeometryLease *held;
static Fault fault;
static bool locked, active;
static unsigned refs, locks, calls, visits, acquires;
static uint8_t before[END - ACTOR], after_stock[END - ACTOR];

static uint32_t at(unsigned i, unsigned off) { return START + i * STRIDE + off; }
static uint32_t record(unsigned i, unsigned n) { return at(i, RECORDS) + n * 36; }
static uint32_t get(uint32_t a) { uint32_t v; memcpy(&v, MEM + a, 4); return v; }
static float value(uint32_t a) { float v; memcpy(&v, MEM + a, 4); return v; }
static void put(uint32_t a, uint32_t v) { memcpy(MEM + a, &v, 4); }
static void scalar(uint32_t a, float v) { memcpy(MEM + a, &v, 4); }
static void previous(float v) { scalar(DESC + 0x12C, v); scalar(MORPHS + 4, v); }
static unsigned order(unsigned j) { return target.list == ALTERNATE ? PARTS - 1 - j : j; }

static void morph(unsigned part, bool up) {
    const unsigned n = info[part].vertices;
    const uint32_t r = record(part, up ? 13 : 12);
    const uint32_t data = at(part, PACKED + (up ? 0x2000 : 0));
    put(r, up ? UP : DOWN);
    put(r + 8, data);
    put(r + 12, n * 3);
    put(r + 16, n * 3);
    scalar(r + 20, up ? 0.25f : 0.5f);
    put(r + 24, n);
    put(r + 28, n);
    for (int k = 0; k < (int)n * 3; ++k) {
        const int16_t delta = (int16_t)(up ? 8 - k % 11 : k % 7 - 5);
        memcpy(MEM + data + k * 2, &delta, 2);
    }
}

static void setup(float old, bool alternate) {
    assert(!held && !locked && !active && !refs);
    fault = VALID;
    acquires = calls = locks = visits = 0;
    owner = (CPU){.r = {1, 2, 3, 4, STACK, 6, 7, 8}, .fs_base = TEB};
    running = &owner;
    target = (EceNoseTarget){{17, 23, MENU, ACTOR, BASE}, FACE, alternate ? ALTERNATE : LIST,
                             PARTS, INDEX, DOWN, UP};
    memset(MEM + ACTOR, 0, END - ACTOR);
    put(PLAYER, ACTOR); put(ACTOR, VTABLE); put(VTABLE + 0x184, GET_FACE);
    put(ACTOR + 0x24, BASE); put(ACTOR + 0x130, RACE);
    put(BASE + 0xC, 7); MEM[BASE + 0x12] = 0x2B; MEM[BASE + 0x24] = 1;
    put(BASE, NPC_VTABLE); put(NPC_VTABLE + 0x28, 0x55B970);
    put(SAVE_SERVICE, SAVES); put(SAVES + 0x3E8, CHANGES);
    put(TEB + 0x2C, TLS_SLOTS); put(TLS_INDEX, 3); put(TLS_SLOTS + 12, THREAD_DATA);
    put(BASE + 0xC4, RACE); put(BASE + 0x15C, MORPHS);
    put(BASE + 0x14C, LIST); MEM[BASE + 0x150] = PARTS;
    put(RACE + 0xC, 0x13746); MEM[RACE + 0x12] = 0x0E;
    put(MENU, 0x10E7404); MEM[MENU + 0x10] = 0x40; put(MENU + 0xF4, 1);
    put(MENU + 0xCC, ROWS); put(MENU + 0xD4, 2); put(MENU + 0xE4, 1);
    MEM[ROW + 0x10] = 1; put(ROW, RACE); put(ROW + 4, SLIDERS); put(ROW + 0xC, INDEX + 1);
    memcpy(MEM + HEIGHT, "Nose Height", 12);
    put(LABEL, HEIGHT); put(DESC + 0x14, 2); put(DESC + 0x18, HEIGHT); put(DESC + 0x120, 1);
    scalar(DESC, -1); scalar(DESC + 4, 1);
    for (unsigned i = 0; i < 19; ++i) scalar(MORPHS + i * 4, (float)i / 32.0f);
    previous(old);
    memcpy(MEM + DOWN, "NoseDown", 9); memcpy(MEM + UP, "NoseUp", 7); memcpy(MEM + OTHER, "Smile", 6);
    put(0x12E3538, MANAGER); scalar(0x107A304, -2); scalar(0x1183144, 0.01f);
    memcpy(MEM + DOWN_LITERAL, "NoseDown", 9); memcpy(MEM + UP_LITERAL, "NoseUp", 7);
    put(0x12593B4, 2); put(0x12593B8, DOWN_LITERAL); put(0x12593BC, UP_LITERAL);

    static const char *const names[] = {"femaleheadchargen.tri", "mouth/mouthhumanfchargen.tri",
                                         "faceparts/femaleheadbrowschargen.tri"};
    for (unsigned i = 0; i < PARTS; ++i) {
        const uint32_t p = at(i, PART), tri = at(i, TRI), table = at(i, TABLE);
        snprintf((char *)MEM + at(i, PATH), 128, "actors/character/character assets/%s", names[i]);
        put(LIST + i * 4, p); put(ALTERNATE + (PARTS - 1 - i) * 4, p);
        put(p + 0xC, 0x51623 + i); MEM[p + 0x12] = 0x0C;
        put(p + 0x3C, i == HEAD ? 1 : i == BROWS ? 6 : 0); put(p + 0x7C, at(i, PATH));
        put(at(i, SHAPE) + 0xB0, at(i, DATA)); put(at(i, DATA) + 8, info[i].vertices);
        put(at(i, ENTRY), 1); put(at(i, ENTRY) + 0x2C, tri);
        put(tri, 0x10BE9D4); put(tri + 4, 1); put(tri + 8, table);
        put(tri + 0x44, at(i, ORDER)); put(tri + 0x48, info[i].records);
        put(table, at(i, RECORDS)); put(table + 8, info[i].records);
        for (unsigned j = 0; j < info[i].records; ++j) {
            MEM[at(i, ORDER) + j] = (uint8_t)j;
            put(record(i, j), OTHER);
        }
        if (i != MOUTH) { morph(i, false); morph(i, true); }
        for (unsigned j = 0; j < 3u * info[i].vertices; ++j)
            scalar(at(i, XYZ) + j * 4, 1.25f + (float)(j % 17));
    }
}

CPU *rt_current_cpu(void) { return running; }
static bool read_memory(void *ctx, uint32_t addr, void *out, size_t n) {
    assert(ctx == &target);
    if (addr < 0x10000 || addr >= EXTENT || n > EXTENT - addr) return false;
    if (locked && addr == at(BROWS, XYZ) &&
        (fault == READ_FAILED || (calls && (fault == POST_READ ||
         (fault == POST_RESTORE_READ && value(MORPHS + 4) == -0.25f))))) return false;
    memcpy(out, MEM + addr, n);
    if (fault == DRIFT && locked && locks == 2 && addr == at(BROWS, XYZ))
        ((uint8_t *)out)[n - 1] ^= 1;
    if (addr == SAVES + 0x3F0 && ((fault == LATE_SUPPRESSED && locks >= 2) || (fault == POST_SUPPRESSED && calls)))
        *(uint8_t *)out |= 1;
    return true;
}

static bool current(void *ctx, EceNoseTarget *out) {
    assert(ctx == &target && !locked);
    *out = target;
    if ((fault == OWNER_CHANGED && locks) || (fault == POST_OWNER && calls)) ++out->scope.menu_generation;
    return fault != NO_OWNER;
}
static bool writable(void *ctx, uint32_t address, size_t size) {
    assert(ctx == &target && locked && active && refs == PARTS);
    if ((address == MORPHS + 4 || address == DESC + 0x12C) && size == 4) return true;
    if (address == at(HEAD, XYZ) && size == 12u * info[HEAD].vertices) return true;
    assert(address == at(BROWS, XYZ) && size == 12u * info[BROWS].vertices);
    return fault != NOT_WRITABLE && !(fault == POST_DENIED && calls);
}

static EceNoseOwnerOps ops = {read_memory, current, writable};

bool ece_geometry_acquire(EceGeometryLease *g, CPU *cpu, uint32_t face, uint32_t list, uint32_t count,
                          EceNoseRead read, void *ctx) {
    assert(!held && !locked && cpu == &owner && read == read_memory && ctx == &target);
    assert(face == FACE && list == target.list && count == PARTS);
    ++acquires;
    if (fault == NO_GEOMETRY) return false;
    held = g;
    g->model_count = g->layout.count = count;
    for (unsigned j = 0; j < count; ++j) {
        unsigned i = order(j);
        g->layout.parts[j] = (EceHeadPart){at(i, PART), at(i, SHAPE), at(i, DATA), at(i, PATH), info[i].vertices};
        EceGeometryModel *m = &g->models[j];
        *m = (EceGeometryModel){.part = at(i, PART), .geometry = at(i, SHAPE), .linked_tri = at(i, TRI),
                                .positions = at(i, POSITIONS)};
        if ((fault == NO_EXTRA && i == BROWS) || (fault == NO_MOUTH_EXTRA && i == MOUTH)) continue;
        m->extra = at(i, EXTRA);
        m->extra_positions = at(i, XYZ);
        m->extra_capacity = m->extra_vertices = info[i].vertices;
        if (i == BROWS && fault == POST_APPENDED) ++m->extra_capacity;
        if (i == BROWS && fault == SHORT_EXTRA) --m->extra_capacity;
        if (i == BROWS && fault == WRONG_TRI) m->linked_tri = at(HEAD, TRI);
        if (i == BROWS && fault == ALIAS_EXTRA) m->extra_positions = at(HEAD, XYZ) + 4;
        if (i == BROWS && fault == ALIASED_CPU) m->positions = at(HEAD, XYZ) + 4;
    }
    return true;
}

bool ece_geometry_current(const EceGeometryLease *g) {
    assert(g == held && !locked);
    return !(fault == STALE_GEOMETRY && locks) && !(fault == POST_GEOMETRY && calls);
}
bool ece_geometry_lock(EceGeometryLease *g) {
    assert(active && refs == PARTS);
    if (!ece_geometry_current(g) || fault == NO_LOCK || (fault == POST_LOCK && calls)) return false;
    ++locks;
    locked = true;
    return true;
}
bool ece_geometry_unlock(EceGeometryLease *g) {
    assert(g == held && locked);
    if (fault == UNLOCK_FAILED) return false;
    locked = false;
    return true;
}
bool ece_geometry_release(EceGeometryLease *g) {
    assert(g == held);
    if (locked) assert(fault == UNLOCK_FAILED && refs == PARTS);
    held = NULL;
    locked = false;
    *g = (EceGeometryLease){0};
    return fault != RELEASE_FAILED;
}

bool ece_tri_stock_active(void) { return active; }
bool ece_tri_stock_begin(CPU *cpu, EceNoseRead read, void *ctx) {
    assert(!locked && held && !active && cpu == &owner && read == read_memory && ctx == &target);
    active = fault != NO_STOCK;
    return active;
}
uint32_t ece_tri_stock_lookup(CPU *cpu, uint32_t path, uint16_t vertices) {
    assert(cpu == &owner && active && !locked && refs < PARTS);
    unsigned i = order(refs);
    assert(path == at(i, PATH) && vertices == info[i].vertices);
    if (fault == NO_LOOKUP && refs == PARTS - 1) return 0;
    if (fault == REENTRY) {
        EceNoseRequest nested = {0};
        assert(!ece_nose_edit_prepare(&nested, &ops, &target, positive, strlen(positive)));
    }
    ++refs;
    put(at(i, ENTRY), 2);
    return at(i, ENTRY);
}
bool ece_tri_stock_current(CPU *cpu) {
    assert(cpu == &owner && active && !locked);
    return true;
}
bool ece_tri_stock_release(CPU *cpu, uint32_t entry) {
    assert(cpu == &owner && active && !locked && refs && entry == at(order(refs - 1), ENTRY));
    assert(get(entry) == 2);
    --refs;
    put(entry, 1);
    return true;
}
bool ece_tri_stock_end(CPU *cpu) {
    assert(cpu == &owner && active && !locked);
    if (refs) {
        assert(fault == UNLOCK_FAILED && !held);
        while (refs) assert(ece_tri_stock_release(cpu, at(order(refs - 1), ENTRY)));
    }
    active = fault == END_BUSY;
    return !active && fault != END_INVALID && fault != UNLOCK_FAILED && fault != NO_LOOKUP;
}

uint64_t skyrim_ece_tri_part_source(const CPU *cpu, uint32_t path, uint32_t entry, uint32_t tri,
                                    SkyrimEcePartInfo *out) {
    unsigned i = (path - START) / STRIDE;
    assert(cpu == &owner && !locked && active && i < PARTS && path == at(i, PATH));
    assert(entry == at(i, ENTRY) && tri == at(i, TRI) && get(entry) == 2);
    *out = info[i];
    if (i == MOUTH && fault == UNKNOWN_MOUTH) out->nose_down = out->nose_up = SKYRIM_ECE_MORPH_UNKNOWN;
    if (i == MOUTH && fault == PARTIAL_MOUTH) out->nose_down = 12;
    if (i == BROWS && fault == WRONG_COUNT) ++out->vertices;
    if (i == BROWS && fault == NO_SOURCE) return 0;
    if ((fault == STALE_SOURCE && locks) || (fault == POST_SOURCE && calls)) return 47 + i;
    return 17 + i;
}

/* The last FaceGen step is authored in both builds. Use distinct signed
 * vectors and binary-exact scales without calling the preview routine. */
static void deform(unsigned i, uint32_t name, float weight) {
    assert(calls == 1 && !locked && refs == PARTS && i == order(visits % PARTS));
    ++visits;
    if (i == MOUTH) return;
    if (fault == STORES_ONLY) return;
    if (i == BROWS && fault == REMOVED_BROWS && visits > PARTS) return;
    for (int k = 0; k < info[i].vertices * 3; ++k) {
        if (i == BROWS && (fault == PARTIAL_BROWS || fault == ZERO_BITS ||
            fault == POST_DENIED || fault == POST_RESTORE_READ || fault == NO_WRITER)) {
            /* Mix untouched, old-morph removal, and predicted components. */
            if (k % 3 == 0 || (k % 3 == 1 && visits > PARTS)) continue;
        }
        uint32_t pos = at(i, XYZ) + k * 4;
        float delta = name == UP ? (8 - k % 11) * 0.25f : (k % 7 - 5) * 0.5f;
        scalar(pos, value(pos) + weight * delta);
    }
}

#ifdef ECE_TEST_STOCK
/* The selected slider, scalar writer, list traversal and record selector
 * run unchanged. Small doubles supply the player's scene and intern pool. */
void rt_call_ic(CPU *c, uint32_t fn, const FnEntry **cache) {
    (void)cache;
    assert(c == &owner && fn == GET_FACE && c->r[1] == ACTOR);
    c->r[0] = FACE;
    c->r[4] += 4;
}
void f_44D240(CPU *c) { assert(c->r[1] == ACTOR); c->r[0] = BASE; c->r[4] += 4; }
void f_F531CC(CPU *c) { fpush(c, fabs(MF64(c->r[4] + 4))); c->r[4] += 4; }
void f_A511C0(CPU *c) {
    uint32_t name = get(c->r[4] + 4);
    assert(name == DOWN_LITERAL || name == UP_LITERAL);
    put(c->r[1], name == DOWN_LITERAL ? DOWN : UP);
    c->r[4] += 8;
}
void f_A511B0(CPU *c) { c->r[4] += 4; }
void f_A48D60(CPU *c) { (void)c; abort(); }
void f_560150(CPU *c) { (void)c; abort(); }
void f_A4BC20(CPU *c) { (void)c; abort(); }
void f_A4C220(CPU *c) { (void)c; abort(); }
void f_5681C0(CPU *c) { assert(c->r[1] == BASE); c->r[0] = target.list == ALTERNATE; c->r[4] += 4; }
void f_568280(CPU *c) { assert(get(c->r[4] + 4) == BASE); c->r[0] = ALTERNATE; c->r[4] += 4; }
void f_5682F0(CPU *c) { assert(get(c->r[4] + 4) == BASE); c->r[0] = PARTS; c->r[4] += 4; }

void f_5A4070(CPU *c) {
    const uint32_t sp = c->r[4], part = get(sp + 8), name_ref = get(sp + 12), name = get(name_ref);
    const unsigned i = (part - START) / STRIDE;
    assert(c == &owner && c->r[1] == MANAGER && get(sp + 4) == FACE);
    assert(i < PARTS && at(i, PART) == part && (name == UP || name == DOWN));
    CPU selector = *c;
    selector.r[1] = at(i, TRI);
    selector.r[4] = STACK + 0x1000;
    put(selector.r[4] + 4, STACK + 0x1020);
    put(selector.r[4] + 8, name_ref);
    f_5A7570(&selector);
    assert(selector.r[0] == (i == MOUTH ? 0 : record(i, name == UP ? 13 : 12)));
    deform(i, name, value(sp + 16));
    c->r[4] += 20;
}
#else
static void step(float v, float weight) {
    for (unsigned j = 0; j < PARTS; ++j) deform(order(j), v > 0 ? UP : DOWN, weight);
}
#endif

uint32_t rt_invoke(CPU *c, uint32_t fn, int argc, const uint32_t *argv) {
    assert(c == &owner && !locked);
    switch (fn) {
    case 0x44D240: assert(!argc && c->r[1] == ACTOR); return fault == OTHER_BASE ? ACTOR : BASE;
    case GET_FACE: assert(!argc && c->r[1] == ACTOR); return fault == OTHER_FACE ? 0 : FACE;
    case 0x5681C0:
        assert(!argc && c->r[1] == BASE);
        /* Only AL is defined for the boolean result. */
        return 0x100u | (target.list == ALTERNATE || fault == OTHER_LIST || (fault == POST_LIST && calls));
    case 0x568280: assert(argc == 1 && argv[0] == BASE); return ALTERNATE;
    case 0x5682F0: assert(argc == 1 && argv[0] == BASE); return fault == OTHER_COUNT ? PARTS - 1 : PARTS;
    default: break;
    }
    assert(fn == 0x87F6E0 && c->r[1] == MENU && argc == 2 && argv[1] == INDEX);
    assert(held && active && refs == PARTS && locks >= 2 && !calls);
    ++calls;
    float chosen;
    memcpy(&chosen, argv, 4);
#ifdef ECE_TEST_STOCK
    assert(c->r[4] == STACK);
    c->r[4] -= 12;
    put(STACK - 12, 0x885611);
    put(STACK - 8, argv[0]); put(STACK - 4, argv[1]);
    f_87F6E0(c);
    assert(c->r[4] == STACK);
#else
    float old = value(MORPHS + 4);
    if (chosen == 0 || old * chosen < 0) {
        step(old, -fabsf(old));
        old = 0;
    }
    if (chosen != 0) step(chosen, fabsf(chosen) - fabsf(old));
    previous(chosen);
#endif
    assert(value(MORPHS + 4) == chosen && value(DESC + 0x12C) == chosen);
    if (fault == POST_SCALAR) scalar(MORPHS + 4, 0);
    if (fault == POST_SLIDER) scalar(DESC + 0x12C, 0);
    if (fault == POST_BROWS) scalar(at(BROWS, XYZ) + info[BROWS].vertices * 12 - 4, 123);
    if (fault == POST_MOUTH) scalar(at(MOUTH, XYZ), 123);
    if (fault == POST_OPTION) scalar(MORPHS + 8, 0.5f);
    if (fault == POST_PRESET) put(MORPHS + 22 * 4, 1);
    if (fault == POST_OTHER_SLIDER) scalar(SLIDERS + 0x12C, 0.25f);
    if (fault == POST_POSITIONS) put(at(HEAD, POSITIONS), 1);
    if (fault == POST_APPENDED) put(at(BROWS, XYZ) + 12 * info[BROWS].vertices, 1);
    if (fault == POST_DELTA) MEM[at(BROWS, PACKED)] ^= 1;
    if (fault == POST_INTERLEAVE) {
        scalar(at(HEAD, XYZ), 1.25f); /* Known old, followed by an unknown final component. */
        put(at(BROWS, XYZ) + info[BROWS].vertices * 12 - 4, 0x7fc00001);
    }
    if (fault == POST_REVERSED) scalar(MORPHS + 4, -0.25f);
    if (fault == PARTIAL_SCALAR) scalar(DESC + 0x12C, -0.25f);
    memcpy(after_stock, MEM + ACTOR, sizeof after_stock);
    for (unsigned j = 0; j < PARTS; ++j) {
        /* Discount only the temporary independent TRI reference. */
        uint32_t address = at(j, ENTRY) - ACTOR;
        memcpy(after_stock + address, before + address, 4);
    }
    c->r[0] = 0x12345;
    return c->r[0];
}

static bool prepare(EceNoseRequest *r, const char *text) {
    return ece_nose_edit_prepare(r, &ops, &target, text, strlen(text));
}

static void finish(EceNoseRequest *r, EceNoseEditResult expected, unsigned writes) {
    const CPU saved = owner;
    memcpy(before, MEM + ACTOR, sizeof before);
    EceNoseEditResult result = ece_nose_edit_finish(r, expected != ECE_EDIT_CANCELLED, running, &ops, &target);
    if (result != expected) fprintf(stderr, "fault %u got %u, expected %u\n", fault, result, expected);
    assert(result == expected && !r->pending);
    assert(!memcmp(saved.r, owner.r, sizeof owner.r));
    assert(!held && !locked && !refs && active == (fault == END_BUSY));
    assert(calls == writes);
    if (!writes || expected == ECE_EDIT_RESTORED || fault == POST_RESTORE_READ)
        assert(!memcmp(before, MEM + ACTOR, sizeof before));
    else if (expected == ECE_EDIT_DISCARD_REQUIRED)
        assert(!memcmp(after_stock, MEM + ACTOR, sizeof after_stock));
    else {
        /* Other NPC morphs and ordinary positions must remain untouched. */
        assert(!memcmp(before + (MORPHS - ACTOR), MEM + MORPHS, 4));
        assert(!memcmp(before + (MORPHS - ACTOR) + 8, MEM + MORPHS + 8, 17 * 4));
        for (unsigned i = 0; i < PARTS; ++i) {
            uint32_t a = at(i, POSITIONS);
            assert(!memcmp(before + (a - ACTOR), MEM + a, info[i].vertices * 12u));
        }
    }
    EceNoseEditResult again = expected == ECE_EDIT_DISCARD_REQUIRED ? expected : ECE_EDIT_REFUSED;
    assert(ece_nose_edit_must_discard() == (expected == ECE_EDIT_DISCARD_REQUIRED));
    assert(ece_nose_edit_finish(r, true, &owner, &ops, &target) == again && calls == writes);
}

static void success(float old, const char *text, bool alternate, float x, unsigned steps, Fault issue) {
    EceNoseRequest r = {0};
    setup(old, alternate);
    fault = issue;
    assert(prepare(&r, text) && !prepare(&r, negative));
    const float chosen = r.chosen[0];
    finish(&r, ECE_EDIT_VERIFIED, 1);
    assert(locks == 3 && visits == PARTS * steps);
    assert(value(DESC + 0x12C) == chosen && value(MORPHS + 4) == chosen);
    assert(value(at(HEAD, XYZ)) == x && value(at(BROWS, XYZ)) == x);
    assert(!memcmp(before + (at(MOUTH, XYZ) - ACTOR), MEM + at(MOUTH, XYZ), info[MOUTH].vertices * 12u));
}

static void refusals(void) {
    EceNoseRequest r = {0};
    setup(-0.25f, false);
    assert(!prepare(&r, "12, 0.75") && !prepare(&r, SLOT "0.75\n12, 0\n"));
    assert(prepare(&r, positive));
    running = &stranger;
    finish(&r, ECE_EDIT_CANCELLED, 0);
    assert(!acquires);
    setup(0.75f, false);
    assert(prepare(&r, positive));
    finish(&r, ECE_EDIT_UNCHANGED, 0);
    assert(!acquires);
    setup(0.745f, false);
    assert(prepare(&r, positive));
    finish(&r, ECE_EDIT_REFUSED, 0); /* Stock deadband would leave the head unchanged. */

#define REJECT(change) do { setup(-0.25f, false); change; \
    assert(!prepare(&r, positive) && !r.pending && !acquires && !calls); } while (0)
    REJECT(running = NULL);
    REJECT(target.scope.profile_generation = 0);
    REJECT(target.scope.menu_generation = 0);
    REJECT(put(PLAYER, BASE));
    REJECT(put(ACTOR + 0x24, RACE));
    REJECT(put(VTABLE + 0x184, 0));
    REJECT(put(BASE + 0xC, 8));
    REJECT(put(BASE + 0x15C, 0x1B11128));
    REJECT(put(NPC_VTABLE + 0x28, 0));
    REJECT(put(SAVE_SERVICE, 0));
    REJECT(put(SAVES + 0x3E8, 0));
    REJECT(put(TLS_INDEX, 0x40000003));
    REJECT(owner.fs_base = 0);
    REJECT(MEM[THREAD_DATA + 0x334] = 1);
    REJECT(MEM[SAVES + 0x3F0] = 1);
    REJECT(put(BASE + 8, 0x4000));
    REJECT(MEM[BASE + 0x24] = 0);
    REJECT(put(RACE + 0xC, 0x13740));
    REJECT(put(MENU, VTABLE));
    REJECT(MEM[MENU + 0x10] = 0);
    REJECT(put(MENU + 0xF4, 0));
    REJECT(put(MENU + 0xE4, 2));
    REJECT(put(ROW, BASE));
    REJECT(put(ROW + 4, 0xFFFFFFFCu));
    REJECT(put(ROW + 0xC, INDEX));
    REJECT(put(DESC + 0x14, 1));
    REJECT(put(DESC + 0x18, OTHER));
    REJECT(put(DESC + 0x120, 2));
    REJECT(scalar(DESC + 4, 0.5f));
    REJECT(previous(NAN));
    REJECT(scalar(DESC + 0x12C, 0));
    REJECT(target.count = ECE_HEAD_PART_LIMIT + 1);
#undef REJECT

#define STALE(change) do { setup(-0.25f, false); assert(prepare(&r, positive)); \
    change; finish(&r, ECE_EDIT_REFUSED, 0); assert(!acquires); } while (0)
    STALE(running = &stranger);
    STALE(++target.scope.profile_generation);
    STALE(++target.scope.menu_generation);
    STALE(put(SAVES + 0x3E8, CHANGES + 0x100));
    STALE(put(TLS_SLOTS + 12, THREAD_DATA + 0x400));
    STALE(MEM[THREAD_DATA + 0x334] = 1);
    STALE(MEM[SAVES + 0x3F0] = 1);
    STALE(target.face += 8);
    STALE(target.list = ALTERNATE);
    STALE(put(LIST + 4, at(BROWS, PART)));
    STALE(previous(0.25f));
    STALE(ops.writable = NULL);
    ops.writable = writable;
    STALE(scalar(DESC, -0.5f));
#undef STALE

    for (Fault f = NO_OWNER; f <= REENTRY; ++f) {
        setup(-0.25f, f == OTHER_COUNT);
        assert(prepare(&r, positive));
        fault = f;
        finish(&r, ECE_EDIT_REFUSED, 0);
    }
    /* Bad record/deltas on the last participating part, forged absence
     * and the wrong head identity must refuse before any write. */
#define BAD_PART(change) do { setup(-0.25f, false); assert(prepare(&r, positive)); \
    change; finish(&r, ECE_EDIT_REFUSED, 0); } while (0)
    BAD_PART(put(record(BROWS, 12), OTHER));
    BAD_PART(put(record(BROWS, 13) + 16, 7));
    BAD_PART(put(record(BROWS, 13) + 4, 1));
    BAD_PART(put(record(BROWS, 13) + 12, 3u * info[BROWS].vertices - 1));
    BAD_PART(put(record(BROWS, 13) + 24, info[BROWS].vertices + 1));
    BAD_PART(scalar(at(BROWS, XYZ), NAN));
    BAD_PART(put(record(MOUTH, 1), UP));
    BAD_PART(put(at(HEAD, PART) + 0xC, 0x51621));
    BAD_PART(MEM[BASE + 0x150] = PARTS - 1);
    BAD_PART(put(0x12593B4, 1));
    BAD_PART(put(0x12593B8, UP_LITERAL));
    BAD_PART(put(0x12593BC, OTHER));
#undef BAD_PART
}

/* Valid removal followed by a malformed sparse addition. A real run
 * occupies one signed byte per marker and counts groups of four. */
static void partial_prediction(void) {
    static const int8_t bad[] = {0, 127, -1};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        setup(-0.25f, false);
        EceNoseRequest request = {0};
        assert(prepare(&request, positive));
        const uint32_t down = record(BROWS, 12), up = record(BROWS, 13);
        const uint16_t n = info[BROWS].vertices;
        put(up + 12, n * 3 + 1); put(up + 16, n * 3 + 1); put(up + 32, 1);
        MEM[get(up + 8) + n * 6] = (uint8_t)bad[i];
        float copy[3 * 102];
        assert(sizeof copy == n * 12u);
        memcpy(copy, MEM + at(BROWS, XYZ), sizeof copy);
        assert(!ece_nose_preview(read_memory, &target, down, up, n, -0.25f, 0.75f, copy));
        assert(!memcmp(copy, MEM + at(BROWS, XYZ), sizeof copy));
        finish(&request, ECE_EDIT_REFUSED, 0);
    }
}

int main(int argc, char **argv) {
    /* Each terminal outcome must survive future menu/profile selections.
     * Start a fresh process per case instead of exposing a reset switch. */
    if (argc == 2 && !strcmp(argv[1], "cases")) {
        for (unsigned i = POST_OWNER; i <= POST_RESTORE_READ; ++i) printf("%u\n", i);
        return 0;
    }
    MEM = calloc(1, EXTENT);
    assert(MEM);
    EceNoseRequest r = {0};
    if (argc == 2) {
        Fault failure = (Fault)atoi(argv[1]);
        assert(failure >= POST_OWNER && failure <= POST_RESTORE_READ);
        setup(failure == ZERO_BITS ? -0.0f : -0.25f, failure == REMOVED_BROWS);
        if (failure == ZERO_BITS) scalar(at(HEAD, XYZ), -0.0f);
        if (failure == NO_WRITER) ops.writable = NULL;
        assert(prepare(&r, positive));
        fault = failure;
        bool reversible = fault >= PARTIAL_BROWS && fault <= ZERO_BITS;
        EceNoseRequest stale = r;
        finish(&r, reversible ? ECE_EDIT_RESTORED : ECE_EDIT_DISCARD_REQUIRED, fault == UNLOCK_FAILED ? 0 : 1);
        fault = VALID;
        assert(ece_nose_edit_finish(&stale, true, &owner, &ops, &target) ==
               (reversible ? ECE_EDIT_REFUSED : ECE_EDIT_DISCARD_REQUIRED));
        assert(!prepare(&r, negative));
        ++target.scope.menu_generation;
        ++target.scope.profile_generation;
        assert(!prepare(&r, negative));
    } else {
        assert(argc == 1);
        refusals();
        partial_prediction();
        success(-0.25f, positive, false, 3.375f, 2, VALID);
        success(0.25f, negative, true, -1.125f, 2, VALID);
        success(0.25f, positive, true, 2.25f, 1, NO_MOUTH_EXTRA);
        success(-0.25f, negative, false, 0, 1, VALID);
        success(0.25f, zero, false, 0.75f, 1, VALID);
        success(-0.25f, zero, true, 1.875f, 1, VALID);
        ops.writable = NULL;
        success(-0.25f, positive, false, 3.375f, 2, VALID);
        /* Even verified memory is insufficient on failed display/mark. */
        assert(ece_nose_edit_discard() == ECE_EDIT_DISCARD_REQUIRED);
        assert(ece_nose_edit_must_discard() && !prepare(&r, negative));
    }
    free(MEM);
    return 0;
}
