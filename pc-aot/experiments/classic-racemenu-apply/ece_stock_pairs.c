/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_stock_pairs.h"

#include <string.h>

enum {
    FIRST = 0x10000, OPTIONS = 0x12593A8, SIGNED = 2, ROWS = 256,
    FIELDS = SKYRIM_ECE_COMMIT_FIELDS, RECORD_BYTES = 36, MAX_RECORDS = 175,
    RECORD_NAME_BYTES = 256
};

typedef struct { EceNoseRead read; void *context; } Map;

static bool bytes(Map m, uint32_t base, uint32_t offset, void *dst, size_t n) {
    return base >= FIRST && (uint64_t)base + offset + n <= UINT64_C(0x100000000) &&
           m.read(m.context, base + offset, dst, n);
}

static uint32_t little_word(const uint8_t *b) {
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static bool word(Map m, uint32_t base, uint32_t offset, uint32_t *out) {
    uint8_t b[4];
    if ((base & 3) || !bytes(m, base, offset, b, sizeof b)) return false;
    *out = little_word(b);
    return true;
}

static bool name_at(Map m, uint32_t address, char *out, unsigned capacity) {
    for (unsigned i = 0; i < capacity; ++i) {
        uint8_t c;
        if (!bytes(m, address, i, &c, 1)) return false;
        out[i] = (char)c;
        if (!c) return i != 0;
        if (c < 32 || c > 126) return false;
    }
    return false;
}

static char fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c; }

static bool same_name(const char *a, const char *b) {
    while (*a && fold(*a) == fold(*b)) { ++a; ++b; }
    return *a == *b;
}

static bool option_name(const char *name, size_t capacity) {
    for (size_t i = 0; i < capacity; ++i) {
        char c = fold(name[i]);
        if (!c) return i != 0;
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_') return false;
    }
    return false;
}

static bool distinct_pairs(const EceStockPair *p, unsigned count) {
    uint32_t fields = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (p[i].field >= FIELDS || (fields & (1u << p[i].field))) return false;
        fields |= 1u << p[i].field;
        for (unsigned s = 0; s < 2; ++s) {
            const char *name = p[i].name[s];
            if (!option_name(name, sizeof p[i].name[s])) return false;
            for (unsigned k = 0; k < 2*i+s; ++k)
                if (same_name(name, p[k/2].name[k%2])) return false;
        }
    }
    return true;
}

bool ece_stock_pairs_read(EceNoseRead read, void *context, const SkyrimEceCommitField *edit,
                          unsigned count, EceStockPair *out) {
    if (!read || !edit || !out || !count || count > FIELDS) return false;
    Map m = {read, context};
    EceStockPair staged[FIELDS] = {0};
    bool rows[ROWS] = {0};
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t field = edit[i].field, index = edit[i].index;
        if (field >= FIELDS || index >= ROWS || rows[index]) return false;
        rows[index] = true;
        const uint32_t row = OPTIONS + 12*field;
        uint32_t type;
        if (!word(m, row, 0, &type) || type != SIGNED) return false;
        staged[i].field = field;
        for (unsigned s = 0; s < 2; ++s) {
            uint32_t address;
            if (!word(m, row, 4 + s*4, &address) ||
                !name_at(m, address, staged[i].name[s], sizeof staged[i].name[s])) return false;
        }
    }
    if (!distinct_pairs(staged, count)) return false;
    memcpy(out, staged, count * sizeof *out);
    return true;
}

typedef struct { uint16_t vertices, records; uint32_t signs[2]; } Coverage;

/* The host independently authenticates each full TRI before creating the
 * lease. Some beards have identical counts and different available signs. */
static const struct { Coverage value; const char *path; } coverage[] = {
    {{996,124,{0x3ffff,0x3ffff}}, "femaleheadchargen.tri"},
    {{176,38,{0x20380,0x20180}}, "eyesfemalechargen.tri"},
    {{141,27,{0x13000,0x13000}}, "mouth/mouthhumanfchargen.tri"},
    {{102,89,{0x2dfeb,0x3bfff}}, "faceparts/femaleheadbrowschargen.tri"},
    {{150,124,{0x3ffff,0x3ffff}}, "faceparts/femaleheadmaskleftsidechargen.tri"},
    {{151,124,{0x3ffff,0x3ffff}}, "faceparts/femaleheadmaskrightsidechargen.tri"},
#define ECE_EXTRA_PART(key, dir, file, path, size, sha, n, records, up, down, minus, plus) {{n,records,{minus,plus}},path},
#include "../../ios/runtime-port/ece_part_identities.h"
#undef ECE_EXTRA_PART
};

static const Coverage *source_coverage(Map m, const EceTriLease *lease) {
    if (!lease->source.generation || lease->part.vertices != lease->source.vertices) return NULL;
    const Coverage *first = NULL;
    bool ambiguous = false;
    for (unsigned i = 0; i < sizeof coverage / sizeof *coverage; ++i) {
        const Coverage *c = &coverage[i].value;
        if (c->vertices != lease->source.vertices || c->records != lease->source.records) continue;
        if (!first) first = c;
        else if (first->signs[0] != c->signs[0] || first->signs[1] != c->signs[1]) ambiguous = true;
    }
    if (!ambiguous) return first;
    char path[160];
    if (!name_at(m, lease->part.tri_path, path, sizeof path)) return NULL;
    for (char *p = path; *p; ++p) *p = *p == '\\' ? '/' : fold(*p);
    const char *s = !strncmp(path, "meshes/", 7) ? path+7 : path;
    static const char prefix[] = "actors/character/character assets/";
    if (strncmp(s, prefix, sizeof prefix-1)) return NULL;
    s += sizeof prefix-1;
    for (unsigned i = 0; i < sizeof coverage / sizeof *coverage; ++i) {
        const Coverage *c = &coverage[i].value;
        if (c->vertices == lease->source.vertices && c->records == lease->source.records &&
            !strcmp(s, coverage[i].path)) return c;
    }
    return NULL;
}

/* Folded hashes avoid repeatedly reading unrelated names. Always compare the
 * actual text on equal hashes, including collisions of distinct strings. */
typedef struct { uint32_t hash, address; } SeenName;

static bool remember_name(Map m, SeenName *seen, unsigned count, uint32_t address, const char *name) {
    uint32_t hash = UINT32_C(2166136261);
    for (const char *p = name; *p; ++p) hash = (hash ^ (uint8_t)fold(*p)) * UINT32_C(16777619);
    for (unsigned i = 0; i < count; ++i) {
        if (seen[i].hash != hash) continue;
        char earlier[RECORD_NAME_BYTES];
        if (address == seen[i].address || !name_at(m, seen[i].address, earlier, sizeof earlier) ||
            same_name(earlier, name)) return false;
    }
    seen[count] = (SeenName){hash, address};
    return true;
}

bool ece_stock_part_records(EceNoseRead read, void *context, const EceTriLease *lease,
                            const EceStockPair *pairs, unsigned count, EceSignedRecord (*out)[2]) {
    if (!read || !lease || !pairs || !out || !count || count > FIELDS || !distinct_pairs(pairs, count))
        return false;
    Map m = {read, context};
    const Coverage *wanted = source_coverage(m, lease);
    if (!wanted) return false;
    uint32_t tri, table, records, total, ordinary, extended, flags, order;
    if (!word(m, lease->entry, 0x2c, &tri) || tri != lease->tri ||
        !word(m, tri, 0x48, &total) || total != wanted->records || total > MAX_RECORDS ||
        !word(m, tri, 8, &table) || !word(m, table, 8, &ordinary) || ordinary != total ||
        !word(m, table, 0x14, &extended) || extended ||
        !word(m, table, 0, &records) || records < FIRST || (records & 3) ||
        (uint64_t)records + total*RECORD_BYTES > UINT64_C(0x100000000) ||
        !word(m, tri, 0x40, &flags) || (flags >> 31) || !word(m, tri, 0x44, &order)) return false;
    /* Every supported source has more than four entries: Classic cannot use
     * the inline four-byte index representation for any of them. */
    uint8_t indices[MAX_RECORDS];
    if (!bytes(m, order, 0, indices, total)) return false;
    bool visited[MAX_RECORDS] = {0};
    SeenName names[MAX_RECORDS];
    EceSignedRecord found[FIELDS][2] = {0};
    for (unsigned i = 0; i < total; ++i) {
        unsigned k = indices[i];
        if (k >= total || visited[k]) return false;
        visited[k] = true;
        uint32_t record = records + k*RECORD_BYTES;
        uint8_t header[RECORD_BYTES];
        if (!bytes(m, record, 0, header, sizeof header)) return false;
        uint32_t address = little_word(header);
        char name[RECORD_NAME_BYTES];
        if (!name_at(m, address, name, sizeof name) ||
            !remember_name(m, names, i, address, name)) return false;
        for (unsigned j = 0; j < count; ++j) {
            for (unsigned s = 0; s < 2; ++s) {
                if (!same_name(name, pairs[j].name[s])) continue;
                if (strcmp(name, pairs[j].name[s])) return false;
                found[j][s] = (EceSignedRecord){ECE_SIGN_PRESENT, record};
            }
        }
    }
    for (unsigned j = 0; j < count; ++j) {
        for (unsigned s = 0; s < 2; ++s) {
            bool expected = (wanted->signs[s] & (1u << pairs[j].field)) != 0;
            if (expected != (found[j][s].state == ECE_SIGN_PRESENT)) return false;
            if (!expected) found[j][s].state = ECE_SIGN_VERIFIED_ABSENT;
            if (pairs[j].field == 1 && found[j][s].address != (s ? lease->up : lease->down)) return false;
        }
    }
    memcpy(out, found, count * sizeof *out);
    return true;
}
