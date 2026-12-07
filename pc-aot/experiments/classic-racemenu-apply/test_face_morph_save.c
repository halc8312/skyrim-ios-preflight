/* SPDX-License-Identifier: GPL-3.0-only */
#include "funcs_exe.h"
#include "lift_prelude.h"
#include "mod_ece_slot.h"
#include "mod_racemenu_preset.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

enum {
    SOURCE = 0x10000, TARGET = 0x11000, WRITER = 0x12000, READER = 0x13000,
    SOURCE_MORPHS = 0x14000, TARGET_MORPHS = 0x15000, STACK = 0x16000,
    DEFAULT_MORPHS = 0x1B11128, MORPH_OFFSET = 0x15C, NOSE = 1, FACE_CHANGED = 0x800,
    OPTIONS = 19, PRESETS = 4, MORPH_BYTES = (OPTIONS + PRESETS) * 4,
    WIRE_BYTES = 1 + 4 + OPTIONS * 4 + 4 + PRESETS * 4
};

#ifndef ECE_TEST_MORPH_TRANSFER
uint8_t *MEM;
#endif
static uint8_t stream[WIRE_BYTES];
static size_t written, consumed;
static uint32_t allocation;

void test_save_morphs(CPU *c);
void test_load_morphs(CPU *c);

// These callbacks transfer bytes only. The guest selects the count, widths,
// addresses, order and presence marker.
void f_686E30(CPU *c) {
    const uint32_t sp = c->r[4], source = M32(sp + 4), size = M32(sp + 8);
    assert(c->r[1] == WRITER && (size == 1 || size == 4));
    assert(M32(sp + 12) == size && M32(sp + 16) == 0 && size <= sizeof stream - written);
    memcpy(stream + written, MEM + source, size);
    written += size;
    c->r[4] += 20;
}

void f_685E20(CPU *c) {
    const uint32_t sp = c->r[4], target = M32(sp + 4), size = M32(sp + 8);
    assert(c->r[1] == READER && (size == 1 || size == 4));
    assert(M32(sp + 12) == size && size <= written - consumed);
    memcpy(MEM + target, stream + consumed, size);
    consumed += size;
    c->r[4] += 16;
}

void f_A48D60(CPU *c) {
    const uint32_t sp = c->r[4];
    assert(allocation && c->r[1] == 0x1B418B0 && M32(sp + 4) == MORPH_BYTES);
    assert(M32(sp + 8) == 0 && M32(sp + 12) == 0);
    c->r[0] = allocation;
    allocation = 0;
    c->r[4] += 16;
}

static void write_morphs(uint32_t npc, uint32_t flag) {
    CPU c = {0};
    M32(WRITER + 0x13) = flag;
    c.r[4] = STACK;
    c.r[6] = WRITER;
    c.r[7] = npc;
    written = 0;
    test_save_morphs(&c);
    assert(c.r[4] == STACK);
}

static void read_morphs(uint32_t flag) {
    CPU c = {0};
    M32(READER + 0x28) = flag;
    c.r[4] = STACK;
    c.r[6] = TARGET;
    c.r[7] = READER;
    consumed = 0;
    test_load_morphs(&c);
    assert(c.r[4] == STACK);
}

#ifdef ECE_TEST_MORPH_TRANSFER
/* Transfer the NPC updated by the actual slider with the flags received
 * at the change-map boundary. Do not restage the value via a second setter. */
float saved_nose_height(uint32_t npc, uint32_t flags) {
    uint8_t expected[MORPH_BYTES];
    uint32_t source = M32(npc + MORPH_OFFSET);
    assert(npc >= 0x20000 && source >= 0x20000 && source != DEFAULT_MORPHS);
    memcpy(expected, MEM + source, sizeof expected);
    write_morphs(npc, 0);
    assert(!written);
    assert(flags == FACE_CHANGED);
    write_morphs(npc, flags);
    assert(written == WIRE_BYTES && stream[0] == 1);
    M32(TARGET + MORPH_OFFSET) = DEFAULT_MORPHS;
    memset(MEM + TARGET_MORPHS, 0xA5, MORPH_BYTES);
    allocation = TARGET_MORPHS;
    read_morphs(flags);
    assert(!allocation && consumed == written && M32(TARGET + MORPH_OFFSET) == TARGET_MORPHS);
    assert(!memcmp(expected, MEM + TARGET_MORPHS, sizeof expected));
    assert(!memcmp(expected, MEM + source, sizeof expected));
    float value;
    memcpy(&value, MEM + TARGET_MORPHS + NOSE * 4, sizeof value);
    return value;
}
#else
static void store_nose(uint32_t bits) {
    CPU c = {0};
    M32(SOURCE + MORPH_OFFSET) = DEFAULT_MORPHS;
    allocation = SOURCE_MORPHS;
    c.r[1] = SOURCE;
    c.r[4] = STACK;
    M32(STACK + 4) = NOSE;
    M32(STACK + 8) = bits;
    f_561180(&c);
    assert(!allocation && c.r[4] == STACK + 12);
    assert(M32(SOURCE + MORPH_OFFSET) == SOURCE_MORPHS && M32(SOURCE_MORPHS + NOSE * 4) == bits);
}

static void check_roundtrip(uint32_t bits) {
    store_nose(bits);
    M32(SOURCE_MORPHS + (OPTIONS + PRESETS - 1) * 4) = 7;
    write_morphs(SOURCE, FACE_CHANGED);
    assert(written == WIRE_BYTES && stream[0] == 1 && stream[1] == OPTIONS && stream[1 + 4 + OPTIONS * 4] == PRESETS);
    for (unsigned i = 0; i < 4; ++i)
        assert(stream[1 + 4 + NOSE * 4 + i] == (uint8_t)(bits >> (8 * i)));

    memset(MEM + SOURCE_MORPHS, 0, MORPH_BYTES);
    M32(TARGET + MORPH_OFFSET) = DEFAULT_MORPHS;
    read_morphs(0x400);
    assert(!consumed && M32(TARGET + MORPH_OFFSET) == DEFAULT_MORPHS);

    memset(MEM + TARGET_MORPHS, 0xA5, MORPH_BYTES);
    allocation = TARGET_MORPHS;
    read_morphs(FACE_CHANGED);
    assert(!allocation && consumed == written && M32(TARGET + MORPH_OFFSET) == TARGET_MORPHS);
    assert(M32(TARGET_MORPHS + NOSE * 4) == bits);
    assert(M32(TARGET_MORPHS) == 0x7F7FFFFF && M32(TARGET_MORPHS + (NOSE + 1) * 4) == 0x7F7FFFFF);
    assert(M32(TARGET_MORPHS + OPTIONS * 4) == UINT32_MAX);
    assert(M32(TARGET_MORPHS + (OPTIONS + PRESETS - 1) * 4) == 7);
}

static void check_slot(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    char *data = malloc(SKYRIM_ECE_SLOT_LIMIT + 1);
    assert(data);
    const size_t n = fread(data, 1, SKYRIM_ECE_SLOT_LIMIT + 1, f);
    assert(!ferror(f) && feof(f) && n <= SKYRIM_ECE_SLOT_LIMIT);
    fclose(f);
    float value = 0;
    assert(skyrim_ece_slot_stock_nose_height(data, n, &value) == SKYRIM_ECE_SLOT_OK);
    free(data);
    uint32_t bits;
    _Static_assert(sizeof value == sizeof bits, "The stock slider uses a 32-bit float");
    memcpy(&bits, &value, sizeof bits);
    check_roundtrip(bits);
}

/* Independent replay of an exact FaceMorphs block read from an owned LE
 * save. Compare all words against the standalone parser and write the
 * stock representation to memory again. No saves are written. */
static void check_wire(bool edit) {
    uint8_t original[WIRE_BYTES], expected[MORPH_BYTES];
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    assert(fread(original,1,sizeof original,stdin)==sizeof original);
    assert(fread(expected,1,sizeof expected,stdin)==sizeof expected);
    if (!edit) assert(fgetc(stdin)==EOF && !ferror(stdin));
    memcpy(stream,original,sizeof original); written=sizeof original;
    M32(TARGET+MORPH_OFFSET)=DEFAULT_MORPHS; allocation=TARGET_MORPHS;
    read_morphs(FACE_CHANGED);
    assert(consumed==written && !allocation && M32(TARGET+MORPH_OFFSET)==TARGET_MORPHS);
    assert(!memcmp(MEM+TARGET_MORPHS,expected,sizeof expected));
    write_morphs(TARGET,FACE_CHANGED);
    assert(written==sizeof original && !memcmp(stream,original,sizeof original));
    if (!edit) return;

    char json[4096], slot[SKYRIM_ECE_NORD_SLOT_CAPACITY];
    size_t length = fread(json, 1, sizeof json, stdin), slot_length;
    assert(feof(stdin) && !ferror(stdin));
    SkyrimRaceMenuPreset selected;
    SkyrimEceStockFace face;
    assert(skyrim_racemenu_preset_parse(json, length, &selected) == SKYRIM_RACEMENU_PRESET_OK);
    assert(skyrim_ece_nord_slot_from_stock(true, selected.morphs, SKYRIM_ECE_STOCK_FIELDS,
                                           slot, sizeof slot, &slot_length) == SKYRIM_ECE_SLOT_OK);
    assert(skyrim_ece_slot_face_preview(slot, slot_length, &face) == SKYRIM_ECE_SLOT_OK);
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        CPU c = {0};
        c.r[1] = TARGET;
        c.r[4] = STACK;
        M32(STACK + 4) = i;
        memcpy(MEM + STACK + 8, &face.value[i], sizeof(float));
        f_561180(&c);
        assert(c.r[4] == STACK + 12 && M32(TARGET + MORPH_OFFSET) == TARGET_MORPHS);
    }
    // Preserve option 18 and every discrete selector from the owner's save.
    memcpy(expected, selected.morphs, SKYRIM_ECE_STOCK_FIELDS * sizeof(float));
    assert(!memcmp(MEM + TARGET_MORPHS, expected, sizeof expected));
    write_morphs(TARGET, FACE_CHANGED);
    assert(written == sizeof original);
    memcpy(original, stream, sizeof original);
    M32(TARGET + MORPH_OFFSET) = DEFAULT_MORPHS;
    allocation = SOURCE_MORPHS;
    read_morphs(FACE_CHANGED);
    assert(!allocation && consumed == written && M32(TARGET + MORPH_OFFSET) == SOURCE_MORPHS);
    assert(!memcmp(MEM + SOURCE_MORPHS, expected, sizeof expected));
    write_morphs(TARGET, FACE_CHANGED);
    assert(written == sizeof original && !memcmp(stream, original, sizeof original));
}
int main(int argc, char **argv) {
    MEM = calloc(1, STACK + 0x200);
    assert(MEM);
    if (argc == 2 && (!strcmp(argv[1], "--ess-wire") || !strcmp(argv[1], "--jslot-wire"))) {
        check_wire(!strcmp(argv[1], "--jslot-wire"));
        free(MEM);
        return 0;
    }
    check_roundtrip(0x3EAAAAAB);
    check_roundtrip(0xBF100001);
    check_roundtrip(0x80000000); // Signed zero also survives byte-for-byte.
    for (int i = 1; i < argc; ++i) check_slot(argv[i]);

    write_morphs(SOURCE, 0x400);
    assert(!written);
    for (unsigned i = 0; i < 2; ++i) {
        M32(SOURCE + MORPH_OFFSET) = i == 0 ? DEFAULT_MORPHS : 0;
        write_morphs(SOURCE, FACE_CHANGED);
        assert(written == 1 && stream[0] == 0);
        M32(TARGET + MORPH_OFFSET) = DEFAULT_MORPHS;
        read_morphs(FACE_CHANGED);
        assert(consumed == 1 && M32(TARGET + MORPH_OFFSET) == DEFAULT_MORPHS);
    }

    free(MEM);
    return 0;
}
#endif
