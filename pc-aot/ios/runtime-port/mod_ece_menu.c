/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_menu.h"
#include "mod_ece_race.h"
#include "classic_mod_layout.h"
#include <strings.h>
#include <math.h>
#include <string.h>

enum { FIRST = 0x10000, END = 0xE0000000u, ROW = 20, STRIDE = 0x134, LIMIT = 256 };
typedef struct { SkyrimEceRead read; void *ctx; } Map;
static bool get(Map m, uint32_t a, uint64_t off, void *out, size_t n) {
    return a >= FIRST && a < END && off <= END - a && n && n <= END - a - off &&
           m.read && m.read(m.ctx, a + (uint32_t)off, out, n);
}
static bool word(Map m, uint32_t a, unsigned off, uint32_t *out) {
    return !(a & 3) && get(m, a, off, out, 4);
}
static bool eq(Map m, uint32_t a, unsigned off, uint32_t v) {
    uint32_t x;
    return word(m, a, off, &x) && v == x;
}
static bool flag(Map m, uint32_t a, unsigned off, unsigned mask, unsigned v) {
    uint8_t x;
    return get(m, a, off, &x, 1) && (x & mask) == v;
}
static bool string(Map m, uint32_t a, unsigned off, unsigned capacity, bool allow_empty) {
    for (unsigned i = 0; i < capacity; ++i) {
        char c;
        if (!get(m, a, off + i, &c, 1)) return false;
        if (!c) return i || allow_empty;
    }
    return false;
}
static bool finite_at(Map m, uint32_t a, unsigned off) {
    float f;
    return get(m, a, off, &f, 4) && isfinite(f);
}

/* A custom form's low 24 bits alone cannot identify its plugin. Read the
 * actual assigned slot at the retained menu and check the same active file
 * still owns it after copying the filename. */
bool skyrim_ece_menu_ygnord_source(SkyrimEceRead read, void *ctx, uint32_t race_id) {
    if (!skyrim_ece_ygnord(race_id)) return false;
    Map m = {read, ctx};
    const unsigned index = race_id >> 24;
    uint32_t handler,count,file;
    static const char expected[] = "EnhancedCharacterEdit.esp";
    char name[sizeof expected];
    return word(m,CLASSIC_DATA_HANDLER,0,&handler) && word(m,handler,CLASSIC_LOADED_COUNT,&count) &&
        count <= 255 && index < count && word(m,handler,CLASSIC_LOADED_MODS+4*index,&file) &&
        flag(m,file,CLASSIC_FILE_INDEX,255,index) &&
        get(m,file,CLASSIC_FILE_NAME,name,sizeof name) && !name[sizeof name-1] && !strcasecmp(name,expected) &&
        eq(m,handler,CLASSIC_LOADED_MODS+4*index,file) && eq(m,CLASSIC_DATA_HANDLER,0,handler);
}

bool skyrim_ece_menu_owner(SkyrimEceRead read, void *ctx, uint32_t menu, uint32_t *actor, uint32_t *base) {
    Map m = {read, ctx};
    uint32_t a, b, race, race_id, sex;
    if (!actor || !base || !eq(m, menu, 0, 0x10E7404) || !flag(m, menu, 0x10, 0x40, 0x40) ||
        !word(m, menu, 0xF4, &sex) || sex>1 || !word(m, 0x1B2E8E4, 0, &a) || !eq(m, a, 0, 0x10D201C) ||
        !eq(m, 0x10D201C, 0x184, 0x731590) || !word(m, a, 0x24, &b) || !eq(m, b, 0, 0x10A5964) ||
        !eq(m, b, 0xC, 7) || !flag(m,b,0x12,255,0x2B) || !flag(m,b,0x24,1,sex) ||
        !word(m,a,0x130,&race) || !eq(m,b,0xC4,race) || !flag(m,race,0x12,255,0x0E) ||
        !word(m,race,0xC,&race_id) || !skyrim_ece_race_head(race_id,sex!=0) ||
        (skyrim_ece_ygnord(race_id) && !skyrim_ece_menu_ygnord_source(read,ctx,race_id))) return false;
    *actor = a; *base = b;
    return true;
}

bool skyrim_ece_menu_descriptors(SkyrimEceRead read, void *ctx, uint32_t menu, SkyrimEceCommit *op) {
    Map m = {read, ctx};
    uint32_t a,b,rows,nrows,idx,row,tab,n,race,label,movie,root,sex;
    if (!op || !skyrim_ece_menu_owner(read, ctx, menu, &a, &b) ||
        !word(m, menu, 8, &movie) || !word(m,movie,0x30,&root) || root < FIRST || root >= END ||
        !word(m,menu,0xf4,&sex) || sex>1 ||
        !word(m,menu,skyrim_ece_race_rows(sex!=0),&rows) || !word(m,menu,skyrim_ece_race_rows(sex!=0)+8,&nrows) || !word(m,menu,0xE4,&idx) ||
        rows < FIRST || idx >= nrows || nrows > LIMIT || (uint64_t)rows + ROW*nrows > END ||
        !word(m,b,0xC4,&race) || !word(m,0x1B18B94,0,&label) || label < FIRST) return false;
    row = rows + ROW*idx;
    if (!eq(m,row,0,race) || !flag(m,row,0x10,255,1) ||
        !word(m,row,4,&tab) || !word(m,row,12,&n) ||
        !n || n > LIMIT || tab < FIRST || (tab & 3) || (uint64_t)tab + n*STRIDE > END) return false;
    unsigned nose = n;
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t d = tab + i*STRIDE;
        uint32_t name;
        if (!word(m,d,0x18,&name) || !string(m,name,0,256,false) || !string(m,d,0x1C,0x104,true) ||
            !finite_at(m,d,0) || !finite_at(m,d,4) || !finite_at(m,d,0xC) || !finite_at(m,d,0x12C)) return false;
        if (name == label && eq(m,d,0x14,2) && eq(m,d,0x120,1)) {
            if (nose != n) return false;
            nose = i;
        }
    }
    if (nose == n) return false;
    op->actor=a; op->base=b; op->movie=movie; op->table=tab; op->count=n; op->index=nose;
    return true;
}

_Static_assert((int)SKYRIM_ECE_STOCK_FIELDS == (int)SKYRIM_ECE_COMMIT_FIELDS, "ECE face fields");

bool skyrim_ece_menu_face(SkyrimEceRead read, void *ctx, const SkyrimEceCommit *anchor,
                          const SkyrimEceStockFace *face, SkyrimEceFaceCommit *out) {
    if (!anchor || !face || !out || !face->present || face->present >> SKYRIM_ECE_STOCK_FIELDS ||
        !anchor->count || anchor->count > LIMIT || (anchor->table & 3) ||
        anchor->table < FIRST || (uint64_t)anchor->table + anchor->count * STRIDE > END) return false;

    const Map m = {read, ctx};
    SkyrimEceCommitField resolved[SKYRIM_ECE_STOCK_FIELDS];
    uint32_t found = 0;
    for (unsigned i = 0; i < anchor->count; ++i) {
        uint32_t row = anchor->table + i * STRIDE, type, field;
        if (!word(m, row, 0x14, &type)) return false;
        if (type != 2) continue;
        if (!word(m, row, 0x120, &field)) return false;
        if (field >= SKYRIM_ECE_STOCK_FIELDS || !(face->present & (1u << field))) continue;
        const uint32_t bit = 1u << field;
        float low, high, shown, chosen = face->value[field];
        if ((found & bit) || !get(m, row, 0, &low, 4) || !get(m, row, 4, &high, 4) ||
            !get(m, row, 0x12C, &shown, 4) || !(low >= -1 && high <= 1 && low < high) ||
            !(chosen >= low && chosen <= high) || !(shown >= low && shown <= high))
            return false;
        SkyrimEceCommitField entry = {.field = field, .index = i};
        if (chosen == shown) chosen = shown; /* Preserve the sign of an existing zero. */
        memcpy(&entry.bits, &chosen, sizeof entry.bits);
        resolved[field] = entry;
        found |= bit;
    }
    if (found != face->present) return false;

    SkyrimEceFaceCommit result = {.anchor = *anchor};
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i)
        if (found & (1u << i)) result.edit[result.fields++] = resolved[i];
    *out = result;
    return true;
}
