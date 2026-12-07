/* SPDX-License-Identifier: GPL-3.0-only
 * Offline extension of the original slider/selector/compressor fixture.
 * The shared fixture supplies the scene, resources, locks and save stream.
 * Its replacement intern callback checks the addresses selected by stock. */
#define main height_fixture_main
#define f_A511C0 height_fixture_intern
#include "test_ece_nose_vertices.c"
#undef f_A511C0
#undef main
#include "mod_racemenu_preset.h"
#ifdef ECE_TEST_BEAST_HEADS
#include "bsa_classic.h"
#endif

enum { FIELDS = 18, WORDS = 19 + 4, PAIRS = 0x12593A8, VECTORS = 0x100000,
       ROW_TABLE = 0x180000, STRIDE = 0x134 };
_Static_assert(FIELDS == (int)SKYRIM_ECE_STOCK_FIELDS, "signed options only");
enum { DELTA_STRIDE = 0x3000 };
_Static_assert(6 * MAX + MAX / 4 < DELTA_STRIDE, "delta allocation stride");
_Static_assert(VECTORS + 2 * FIELDS * DELTA_STRIDE <= ROW_TABLE, "delta storage must not overlap the descriptor array");
static Morph morph[FIELDS][2];
static uint32_t key[FIELDS][2], words[WORDS];
static unsigned field;

void f_A511C0(CPU *c) {
    uint32_t name = M32(c->r[4] + 4);
    assert(name == key[field][0] || name == key[field][1]);
    M32(c->r[1]) = name == key[field][0] ? DOWN : UP;
    c->r[4] += 8;
}

static uint32_t word(void) {
    uint32_t n;
    assert(fread(&n, sizeof n, 1, stdin) == 1);
    return n;
}

/* Descriptor order intentionally differs from FaceMorphs order. */
static unsigned row_index(unsigned i) { return FIELDS - 1 - i; }
static unsigned row(unsigned i) { return ROW_TABLE + STRIDE * row_index(i); }

static SkyrimEceStockFace read_part(void) {
    vertices = word();
    unsigned count = word(), length = word();
    assert(vertices && vertices <= MAX && count && count < 176 && length && length <= SKYRIM_ECE_SLOT_LIMIT);
    char *slot = malloc(length);
    assert(slot && fread(slot, 1, length, stdin) == length);
    SkyrimEceStockFace face;
    assert(skyrim_ece_slot_face_preview(slot, length, &face) == SKYRIM_ECE_SLOT_OK);
    assert(face.present == (1u << FIELDS) - 1);
    free(slot);

    /* Prepare the real compressor's threshold before reading the records.
     * Each ordinal is 1-based, or zero for a fully checked absence. */
    MF32(0x1183144) = 0.01f;
    for (unsigned i = 0; i < FIELDS; ++i) {
        assert(word() == skyrim_ece_slot_field_id(i));
        for (unsigned j = 0; j < 2; ++j) {
            key[i][j] = word();
            unsigned ordinal = word();
            assert(ordinal <= count);
            if (!ordinal) continue;
            uint32_t record = RECORDS + 36 * (ordinal - 1);
            assert(!M32(record + 8));
            load_morph(&morph[i][j], record, VECTORS + DELTA_STRIDE * (2 * i + j));
        }
    }
    /* Let the shared setup read the original vertices with an empty table.
     * Populate its actual extent and per-field bindings independently. */
    setup();
    num_records = count;
    M32(TABLE + 8) = M32(TRI + 0x48) = count;
    for (unsigned i = 0; i < count; ++i) M8(INDICES + i) = i;
    M32(ROWS + 4) = ROW_TABLE;
    for (unsigned i = 0; i < FIELDS; ++i) {
        M32(PAIRS + 12 * i) = 2;
        M32(PAIRS + 12 * i + 4) = key[i][0];
        M32(PAIRS + 12 * i + 8) = key[i][1];
        M32(row(i) + 0x120) = i;
    }
    return face;
}

static void bind_field(unsigned i) {
    field = i;
    down = morph[i][0]; up = morph[i][1];
    for (unsigned k = 0; k < num_records; ++k) M32(RECORDS + 36 * k) = OTHER_NAME + 4 * (k + 1);
    if (down.record) M32(down.record) = DOWN;
    if (up.record) M32(up.record) = UP;
}

static void reset_shape(void) {
    memcpy(initial, original_tri, size());
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());
    for (unsigned i = 0; i < FIELDS; ++i) words[i] = M32(row(i) + 0x12C) = 0;
    for (unsigned i = FIELDS; i < WORDS; ++i) words[i] = 0x3F000000u + i;
    memcpy(MEM + MORPHS, words, sizeof words);
}

static void adjust(float value) {
    float old = MF32(MORPHS + 4 * field);
    memcpy(predicted, expected, size());
    bool both_or_neither = !!down.record == !!up.record;
    assert(ece_nose_preview(guest_read, MEM, down.record, up.record, vertices,
                            old, value, predicted) == both_or_neither);
    if (!both_or_neither) assert(!memcmp(predicted, expected, size()));
    /* read_part takes only tables validated to EOF and pinned by part.
     * A zero ordinal in that table is positive evidence of absence. */
    memcpy(predicted, expected, size());
    EceSignedRecord signs[2] = {
        {down.record ? ECE_SIGN_PRESENT : ECE_SIGN_VERIFIED_ABSENT, down.record},
        {up.record ? ECE_SIGN_PRESENT : ECE_SIGN_VERIFIED_ABSENT, up.record}
    };
    assert(ece_signed_pair_preview(guest_read, MEM, signs[0], signs[1], vertices, old, value, predicted));

    /* Whether a record exists or not, stock visits each signed branch.
     * f_AC1070 checks the selector's hit/miss and every output component
     * after EACH visit against the independent raw signed vector reference. */
    unsigned count = 0;
    if (!value || (old < 0 && value > 0) || (old > 0 && value < 0)) {
        steps[count++] = (Step){old < 0 ? DOWN : UP, -fabsf(old)};
        old = 0;
    }
    float delta = fabsf(value) - fabsf(old);
    if (fabsf(delta) > 0.01f) steps[count++] = (Step){value < 0 ? DOWN : UP, delta};
    calls = 0;
    cpu = (CPU){0}; cpu.r[1] = MENU; cpu.r[4] = STACK;
    M32(STACK) = 0x885611; MF32(STACK + 4) = value; M32(STACK + 8) = row_index(field);
    f_87F6E0(&cpu);
    assert(!lock_count && !cpu.top && cpu.r[4] == STACK + 12 && calls == count);
    memcpy(words + field, &value, sizeof value);
    assert(!memcmp(MEM + MORPHS, words, sizeof words));
    for (unsigned i = 0; i < FIELDS; ++i)
        assert(M32(row(i) + 0x120) == i && M32(row(i) + 0x12C) == words[i]);
    assert(!memcmp(MEM + POSITIONS, expected, size()));
    assert(!memcmp(predicted, expected, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);
}

static unsigned moved(void) {
    unsigned n = 0;
    for (unsigned i = 0; i < vertices * 3; i += 3)
        n += initial[i] != expected[i] || initial[i + 1] != expected[i + 1] || initial[i + 2] != expected[i + 2];
    return n;
}

int main(int argc, char **argv) {
#ifdef ECE_TEST_BEAST_HEADS
    if (argc == 4 && !strcmp(argv[1], "--read-original-member")) {
#ifdef _WIN32
        assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
        SkyrimBsa *archive = NULL;
        assert(!skyrim_bsa_open(argv[2], &archive));
        unsigned matches = 0;
        for (size_t i = 0; i < skyrim_bsa_count(archive); ++i) {
            if (strcmp(skyrim_bsa_name(archive, i), argv[3])) continue;
            uint8_t *bytes;
            size_t size;
            assert(!skyrim_bsa_read_limited(archive, i, 2 * 1024 * 1024, &bytes, &size));
            assert(fwrite(bytes, 1, size, stdout) == size);
            free(bytes);
            ++matches;
        }
        skyrim_bsa_close(archive);
        return matches != 1;
    }
#endif
    if (argc == 4 && !strcmp(argv[1], "--convert-racemenu")) {
        char json[2048], slot[SKYRIM_ECE_NORD_SLOT_CAPACITY];
        size_t length = fread(json, 1, sizeof json, stdin), slot_size = 0;
        SkyrimRaceMenuPreset parsed;
        assert(length && feof(stdin));
        assert(skyrim_racemenu_preset_parse(json, length, &parsed) == SKYRIM_RACEMENU_PRESET_OK);
        uint32_t race = (uint32_t)strtoul(argv[2], NULL, 10);
        assert(skyrim_ece_slot_from_stock(race, atoi(argv[3]) != 0, parsed.morphs, FIELDS,
                                          slot, sizeof slot, &slot_size) == SKYRIM_ECE_SLOT_OK);
#ifdef _WIN32
        assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
        assert(fwrite(slot, 1, slot_size, stdout) == slot_size);
        return 0;
    }
    bool male = argc > 2 && !strcmp(argv[argc - 1], "--male");
    if (male) --argc;
    const bool report_xyz = argc == 3 && !strcmp(argv[2], "--dense-xyz");
    const bool loaded = argc == 3 && !strcmp(argv[2], "--loaded-face");
    assert(argc == 2 || report_xyz || loaded);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
    if (report_xyz) assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    compressed = atoi(argv[1]) != 0;
    MEM = calloc(1, EXTENT); assert(MEM);
    uint32_t selected = 0, prior[WORDS] = {0};
    if (loaded) {
        selected = word();
        for (unsigned i = 0; i < WORDS; ++i) prior[i] = word();
    }
    SkyrimEceStockFace face = read_part();
    if (male) {
        M32(MENU + 0xF4) = 0;
        M32(MENU + 0xC0) = ROWS;
        M32(MENU + 0xCC) = 0; /* The female array cannot supply any row. */
    }
    if (!loaded) selected = face.present;
    if (argc == 2) {
        for (unsigned i = 0; i < FIELDS; ++i) {
            bind_field(i);
            reset_shape(); adjust(-1); printf("%u ", moved());
            reset_shape(); adjust(1); printf("%u ", moved());
            adjust(0.375f); adjust(-0.625f); adjust(0.75f); adjust(0.75f); adjust(0);
            adjust(-0.01f); adjust(0.005f); adjust(0);
        }
    }
    /* Exercise only the 18 stock rows of the owned Nord preset in index
     * order. The fixture's transfer checks all 23 words after stock save
     * and load of the FaceMorphs subrecord. It does not load a game. */
    reset_shape();
    if (loaded) {
        assert(selected && !(selected & ~face.present));
        /* Reconstruct a non-neutral starting shape by running the original
         * morph setters on these save coefficients, then verify the edit.
         * The already-reviewed save wire test exercises the reader itself. */
        memcpy(words + FIELDS, prior + FIELDS, (WORDS - FIELDS) * sizeof(*words));
        memcpy(MEM + MORPHS + FIELDS * sizeof(*words), words + FIELDS, (WORDS - FIELDS) * sizeof(*words));
        for (unsigned i = 0; i < FIELDS; ++i) {
            float initial_value;
            memcpy(&initial_value, &prior[i], sizeof initial_value);
            bind_field(i);
            adjust(initial_value);
        }
        assert(!memcmp(words, prior, sizeof prior));
    }
    for (unsigned i = 0; i < FIELDS; ++i) {
        if (!(selected & (1u << i))) continue;
        bind_field(i);
        adjust(face.value[i]);
    }
    if (loaded) {
        for (unsigned i = 0; i < FIELDS; ++i)
            if (selected & (1u << i)) memcpy(prior + i, face.value + i, sizeof(float));
        assert(!memcmp(MEM + MORPHS, prior, sizeof prior));
    }
    assert(saved_nose_height(BASE, finish_face_update()) == MF32(MORPHS + 4));
    if (report_xyz) {
        assert(!compressed && fwrite(MEM + POSITIONS, 1, size(), stdout) == size());
    } else printf("%u\n", moved());
    free(MEM);
    return 0;
}
