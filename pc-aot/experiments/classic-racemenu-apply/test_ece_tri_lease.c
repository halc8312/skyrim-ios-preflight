/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_tri_lease.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

enum {
    DOWN = 0x20000, UP = 0x20020, OTHER = 0x20040, ALIAS = 0x20060,
#ifdef ECE_TEST_STOCK
    START = 0x20010000,
#else
    START = 0x30000,
#endif
    STRIDE = 0x4000, PART = 0, GEOMETRY = 0x100,
    DATA = 0x200, PATH = 0x300, HOLDER = 0x500, ENTRY = 0x600, TRI = 0x700,
    TABLE = 0x800, ORDER = 0x900, RECORDS = 0xA00, HEAD = 0, MOUTH, BROWS, PARTS
};
enum {
    GOOD, DROP_CACHE, AUTH_FAILED, FAILED_LOOKUP, MISSING_DOWN, EXTRA_DUPLICATE, OTHER_INTERN,
    NO_ABSENCE_RULE, OMIT_HEAD, PARTIAL_ABSENCE, SHORT_TABLE, BAD_INDEX, UNKNOWN_MODIFIERS,
    REPEATED_INDEX, TRUNCATED_ORDER, BAD_INLINE, OLD_SHAPE, COLLISION, BAD_PATH, EXCESS_PARTS,
    STALE_SOURCE, STALE_ENTRY, CHANGED_PATH, REENTER, RECHECK_COPY, CANCEL, LATE_FAILURE, CASES
};

typedef struct {
    EceHeadLayout layout;
    EceTriSource sources[PARTS];
    unsigned mode, held, released, inspected;
} Fixture;

uint8_t *MEM;
static uint32_t at(unsigned part, unsigned field) { return START + part * STRIDE + field; }
static uint32_t record(unsigned part, unsigned i) { return at(part, RECORDS) + 36 * i; }

static uint32_t read32(uint32_t a) {
    uint32_t n;
    memcpy(&n, MEM + a, sizeof n);
    return n;
}
static void put(uint32_t a, uint32_t n) { memcpy(MEM + a, &n, sizeof n); }

enum { MEM_SIZE = START + PARTS * STRIDE };
static bool read_memory(void *ctx, uint32_t address, void *out, size_t n);
#ifdef ECE_TEST_STOCK
#include "test_ece_tri_lease_stock.h"
#endif

static bool read_memory(void *ctx, uint32_t address, void *out, size_t n) {
    assert(ctx && (n == 1 || n == 4));
    if (address < 0x10000 || address > MEM_SIZE - n) return false;
    memcpy(out, MEM + address, n);
    return true;
}

static uint32_t acquire(void *context, uint32_t path, uint16_t vertices) {
    Fixture *f = context;
    unsigned i = f->held;
    assert(i < PARTS && path == at(i, PATH) && vertices == f->layout.parts[i].vertices);
    bool fail = f->mode == FAILED_LOOKUP && i == BROWS;
    uint32_t entry = at(i, ENTRY);
    assert(read32(entry) == 1);
#ifdef ECE_TEST_STOCK
    assert(stock_lookup(path, vertices, fail) == (fail ? 0 : entry));
#else
    if (!fail) put(entry, 2);
#endif
    if (fail) return 0;
    assert(read32(entry) == 2);
    ++f->held;
    return entry;
}

static void release(void *context, uint32_t entry) {
    Fixture *f = context;
    assert(f->released < f->held && entry == at(f->held - ++f->released, ENTRY));
    assert(read32(entry) == (f->mode == DROP_CACHE ? 1u : 2u));
#ifdef ECE_TEST_STOCK
    stock_release(entry);
#else
    put(entry, read32(entry) - 1);
#endif
}

/* Only this fixture supplies source authentication. The service backing
 * and guest scene objects are authored, not an in-game cache or request. */
static bool source(void *context, const EceHeadPart *part, uint32_t entry, uint32_t tri, EceTriSource *out) {
    Fixture *f = context;
    unsigned i = (part->part - START) / STRIDE;
    if (i >= f->held || entry != at(i, ENTRY) || tri != at(i, TRI) ||
        (f->mode == AUTH_FAILED && i == BROWS)) return false;
    *out = f->sources[i];
    return true;
}

static const EceTriLeaseOps ops = {read_memory, acquire, release, source};

static bool inspect(void *user, const EceTriLeaseSet *set) {
    Fixture *f = user;
    assert(++f->inspected == 1 && f->held == PARTS && f->released == 0 && set->count == PARTS);
    for (unsigned i = 0; i < PARTS; ++i) {
        const EceTriLease *l = &set->leases[i];
        assert(l->entry == at(i, ENTRY) && l->tri == at(i, TRI));
        assert(l->source.without_nose == (i == MOUTH));
        assert(l->down == (i == MOUTH ? 0 : record(i, 12)) && l->up == (i == MOUTH ? 0 : record(i, 13)));
        if (f->mode == DROP_CACHE) {
#ifdef ECE_TEST_STOCK
            stock_drop_cache(i);
#else
            put(l->entry, 1);
#endif
        }
        assert(read32(l->entry) == (f->mode == DROP_CACHE ? 1u : 2u));
#ifdef ECE_TEST_STOCK
        stock_names(l, DOWN, l->down);
        stock_names(l, UP, l->up);
#endif
    }
    assert(ece_tri_lease_recheck(set));
    switch (f->mode) {
    case STALE_SOURCE:
        ++f->sources[HEAD].generation;
        assert(!ece_tri_lease_recheck(set));
        --f->sources[HEAD].generation;
        assert(!ece_tri_lease_recheck(set));
        break;
    case STALE_ENTRY:
        put(at(HEAD, ENTRY + 0x2C), at(BROWS, TRI));
        assert(!ece_tri_lease_recheck(set));
        put(at(HEAD, ENTRY + 0x2C), at(HEAD, TRI));
        break;
    case CHANGED_PATH:
        MEM[at(HEAD, PATH)] ^= 1;
        assert(!ece_tri_lease_recheck(set));
        MEM[at(HEAD, PATH)] ^= 1;
        break;
    case REENTER:
        assert(!ece_tri_lease_visit(&f->layout, DOWN, UP, &ops, f, inspect, user));
        break;
    case RECHECK_COPY: {
        EceTriLeaseSet copy = *set;
        assert(!ece_tri_lease_recheck(&copy));
        break;
    }
    case CANCEL: return false;
    case LATE_FAILURE: ++f->sources[MOUTH].generation; break;
    default: break;
    }
    return true; /* A failed recheck must still fail the outer visit. */
}

static void prepare(Fixture *f) {
    strcpy((char *)MEM + DOWN, "NoseDown");
    strcpy((char *)MEM + UP, "NoseUp");
    strcpy((char *)MEM + OTHER, "Other");
    strcpy((char *)MEM + ALIAS, "NoseUp");
    const uint16_t vertices[] = {996, 141, 102}, records[] = {124, 27, 89};
    const char *paths[] = {
        "Actors\\Character\\Character Assets\\FemaleHeadCharGen.tri",
        "actors/character/character assets/mouth/mouthhumanfchargen.tri",
        "meshes/actors/character/character assets/faceparts/femaleheadbrowschargen.tri"
    };
    const uint32_t types[] = {1, 0, 6};
    f->layout.count = PARTS;
    for (unsigned i = 0; i < PARTS; ++i) {
        memset(MEM + at(i, PART), 0, STRIDE);
        f->layout.parts[i] = (EceHeadPart){at(i, PART), at(i, GEOMETRY), at(i, DATA), at(i, PATH), vertices[i]};
        f->sources[i] = (EceTriSource){i + 1, vertices[i], records[i],
                                      i == MOUTH ? 0 : 12, i == MOUTH ? 0 : 13, i == MOUTH};
        MEM[at(i, PART + 0x12)] = 0x0C;
        put(at(i, PART + 0x0C), 0x51623 + i);
        put(at(i, PART + 0x3C), types[i]);
        put(at(i, PART + 0x7C), at(i, PATH));
        strcpy((char *)MEM + at(i, PATH), paths[i]);
        put(at(i, GEOMETRY + 0xB0), at(i, DATA));
        put(at(i, DATA + 8), vertices[i]);
        put(at(i, HOLDER + 0x1C), at(i, ENTRY));
        put(at(i, ENTRY), 1);
        put(at(i, ENTRY + 0x2C), at(i, TRI));
        put(at(i, TRI), 0x10BE9D4);
        put(at(i, TRI + 4), 1);
        put(at(i, TRI + 8), at(i, TABLE));
        put(at(i, TRI + 0x44), at(i, ORDER));
        put(at(i, TRI + 0x48), records[i]);
        put(at(i, TABLE), at(i, RECORDS));
        put(at(i, TABLE + 8), records[i]);
        for (unsigned j = 0; j < records[i]; ++j) {
            MEM[at(i, ORDER + j)] = (uint8_t)(records[i] - j - 1);
            put(record(i, j), i == MOUTH ? OTHER : j == 12 ? DOWN : j == 13 ? UP : OTHER);
        }
    }
    switch (f->mode) {
    case MISSING_DOWN: put(record(BROWS, 12), OTHER); break;
    case EXTRA_DUPLICATE: put(record(BROWS, 22), UP); break;
    case OTHER_INTERN: put(record(BROWS, 13), ALIAS); break;
    case NO_ABSENCE_RULE: f->sources[MOUTH].without_nose = false; break;
    case OMIT_HEAD:
        f->sources[HEAD].without_nose = true;
        f->sources[HEAD].down_index = f->sources[HEAD].up_index = 0;
        put(record(HEAD, 12), OTHER);
        put(record(HEAD, 13), OTHER);
        break;
    case PARTIAL_ABSENCE: put(record(MOUTH, 8), ALIAS); break;
    case SHORT_TABLE: put(at(MOUTH, TABLE + 8), 26); break;
    case BAD_INDEX: MEM[at(MOUTH, ORDER)] = 27; break;
    case UNKNOWN_MODIFIERS: put(at(MOUTH, TABLE + 0x14), 1); break;
    case REPEATED_INDEX: MEM[at(MOUTH, ORDER)] = 0; break;
    case TRUNCATED_ORDER: put(at(MOUTH, TRI + 0x44), UINT32_MAX); break;
    case BAD_INLINE: put(at(MOUTH, TRI + 0x40), UINT32_C(0x80000000)); break;
    case OLD_SHAPE: put(at(BROWS, DATA + 8), 101); break;
    case COLLISION: f->layout.parts[BROWS] = f->layout.parts[HEAD]; break;
    case BAD_PATH: strcpy((char *)MEM + at(BROWS, PATH), "../brows.tri"); break;
    case EXCESS_PARTS: f->layout.count = ECE_HEAD_PART_LIMIT + 1; break;
    default: break;
    }
}

int main(void) {
    MEM = calloc(MEM_SIZE, 1);
    assert(MEM);
    for (unsigned mode = 0; mode < CASES; ++mode) {
        Fixture f = {.mode = mode};
        prepare(&f);
#ifdef ECE_TEST_STOCK
        stock_init(&f);
#endif
        uint8_t scene[PARTS][HOLDER];
        for (unsigned i = 0; i < PARTS; ++i) memcpy(scene[i], MEM + at(i, PART), HOLDER);
        bool ok = ece_tri_lease_visit(&f.layout, DOWN, UP, &ops, &f, inspect, &f);
        assert(ok == (mode == GOOD || mode == DROP_CACHE));
        assert(f.inspected == (mode <= DROP_CACHE || mode >= STALE_SOURCE));
        assert(f.held == f.released && !ece_tri_lease_recheck(NULL));
        if (mode >= OLD_SHAPE && mode <= EXCESS_PARTS) assert(!f.held);
        if (mode == AUTH_FAILED) assert(f.held == PARTS);
        if (mode == FAILED_LOOKUP) assert(f.held == PARTS - 1);
        for (unsigned i = 0; i < PARTS; ++i) {
            assert(!memcmp(scene[i], MEM + at(i, PART), HOLDER));
            assert(read32(at(i, ENTRY)) == (mode != DROP_CACHE));
        }
#ifdef ECE_TEST_STOCK
        stock_done(&f);
#endif
    }
    free(MEM);
    return 0;
}
