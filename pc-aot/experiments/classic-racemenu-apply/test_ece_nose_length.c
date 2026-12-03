/* SPDX-License-Identifier: GPL-3.0-only
 * Offline option 0 only. Reuse the authored backing and independent vertex
 * reference from the option 1 fixture without modifying the lifted setter. */
#if defined(ECE_LENGTH_PORTABLE)
#include "ece_nose_preview.h"
#include <assert.h>
#include <string.h>

/* Different packed groups for short and long, both including one residual
 * vertex. Integer vectors and dyadic coefficients allow exact comparisons. */
static uint8_t heap[256];
static bool read_length(void *context, uint32_t at, void *out, size_t n) {
    uint32_t off = at - 0x10000u;
    if (context != heap || off >= sizeof heap || n > sizeof heap - off) return false;
    memcpy(out, heap + off, n); return true;
}

int main(void) {
    const uint32_t shorten[] = {1, 0, 0x10080, 16, 16, 0x3f000000, 5, 9, 2};
    const uint32_t lengthen[] = {2, 0, 0x100C0, 4, 4, 0x3f800000, 1, 9, 1};
    const int16_t left[] = {-4, 2, 0, 4, 1, 0, -1, -2, 3, 0, 0, 0, 4, 6, -8};
    const int16_t right[] = {6, -4, 2};
    memcpy(heap, shorten, sizeof shorten); memcpy(heap + 64, lengthen, sizeof lengthen);
    memcpy(heap + 128, left, sizeof left); memcpy(heap + 192, right, sizeof right);
    heap[158] = 1; heap[159] = 255; heap[198] = 254;
    float at[27] = {0}, earlier[27];
    const float targets[] = {-0.75f, 0.5f, -0.25f, 0};
    float previous = 0;
    for (unsigned i = 0; i < sizeof targets / sizeof *targets; ++i) {
        float value = targets[i];
        assert(ece_nose_preview(read_length, heap, 0x10000, 0x10040, 9, previous, value, at));
        for (unsigned k = 0; k < 27; ++k) {
            float near = k < 12 ? left[k] : k >= 24 ? left[k - 12] : 0;
            float far = k >= 24 ? right[k - 24] : 0;
            assert(at[k] == (value < 0 ? -value * 0.5f * near : value * far));
        }
        previous = value;
    }
    memcpy(earlier, at, sizeof at);
    assert(ece_nose_preview(read_length, heap, 0, 0, 9, -0.5f, 0.5f, at));
    assert(!ece_nose_preview(read_length, heap, 0x10000, 0, 9, -0.5f, 0.5f, at));
    assert(!memcmp(earlier, at, sizeof at));
    const EceSignedRecord absent = {ECE_SIGN_VERIFIED_ABSENT, 0}, known = {ECE_SIGN_PRESENT, 0x10000};
    const EceSignedRecord invalid[] = {{ECE_SIGN_UNKNOWN, 0}, {ECE_SIGN_UNKNOWN, 0x10000},
        {ECE_SIGN_VERIFIED_ABSENT, 0x10000}, {ECE_SIGN_PRESENT, 0}, {ECE_SIGN_PRESENT, 0x8000}};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        assert(!ece_signed_pair_preview(read_length, heap, known, invalid[i], 9, -0.5f, 0.5f, at));
        assert(!ece_signed_pair_preview(read_length, heap, invalid[i], absent, 9, 0, 0, at));
        assert(!memcmp(earlier, at, sizeof at));
    }
    assert(!ece_signed_pair_preview(read_length, heap, known, known, 9, -0.5f, 0.5f, at));
    /* Negative is removed first crossing zero. If the second record's
     * data cannot be read, none of that first change may be published. */
    assert(!ece_signed_pair_preview(read_length, heap, known, (EceSignedRecord){ECE_SIGN_PRESENT, 0x20000},
                                    9, -0.5f, 0.5f, at));
    assert(!memcmp(earlier, at, sizeof at));
    assert(ece_signed_pair_preview(read_length, heap, known, absent, 9, 0, 0.5f, at));
    assert(!memcmp(earlier, at, sizeof at));
    assert(ece_signed_pair_preview(read_length, heap, known, absent, 9, 0.5f, -0.5f, at));
    assert(at[0] == -1.0f && at[1] == 0.5f);
    assert(ece_signed_pair_preview(read_length, heap, known, absent, 9, -0.5f, 0.5f, at));
    assert(!memcmp(earlier, at, sizeof at));
    return 0;
}

#elif defined(ECE_LENGTH_TRANSFER)
#define ECE_TEST_MORPH_TRANSFER
#include "test_face_morph_save.c"

/* Reuse both original loops and the full-record integrity check. Inspect
 * the serialized first float and the sentinel in the neighboring word. */
uint32_t length_roundtrip(uint32_t npc, uint32_t flags, float length, float height) {
    assert(saved_nose_height(npc, flags) == height);
    assert(stream[1] == OPTIONS && !memcmp(stream + 5, &length, 4));
    assert(!memcmp(stream + 9, &height, 4));
    return TARGET;
}

#else
#define main height_fixture_main
#define f_A511C0 fixture_height_intern
#include "test_ece_nose_vertices.c"
#undef f_A511C0
#undef main

enum { SHORT_NAME = 0x10A53EC, LONG_NAME = 0x10A53E0 };
static const float height = 0.28125f;
uint32_t length_roundtrip(uint32_t npc, uint32_t flags, float length, float height);

/* DOWN/UP are the existing fixture's two interned keys. Only the actual
 * Short/Long stock names may resolve to them. An option 1 lookup fails. */
void f_A511C0(CPU *c) {
    uint32_t key = M32(c->r[4] + 4);
    assert(key == SHORT_NAME || key == LONG_NAME);
    M32(c->r[1]) = key == SHORT_NAME ? DOWN : UP;
    c->r[4] += 8;
}

static float get_option(uint32_t npc, unsigned option) {
    CPU tmp = {0};
    CPU *c = &tmp;
    c->r[1] = npc; c->r[4] = STACK;
    M32(STACK + 4) = option;
    f_5611D0(c);
    assert(c->r[4] == STACK + 8);
    float value = (float)ST(0);
    fpop(c);
    assert(!c->top);
    return value;
}

static void fresh(void) {
    memcpy(initial, original_tri, size());
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());
    MF32(MORPHS) = MF32(ROW + 0x12C) = 0;
    MF32(MORPHS + 4) = height;
}

static void adjust_length(float value, Step first, Step second) {
    memcpy(predicted, MEM + POSITIONS, size());
    assert(ece_nose_preview(guest_read, MEM, down.record, up.record, vertices,
                            get_option(BASE, 0), value, predicted));
    steps[0] = first; steps[1] = second; calls = 0;
    cpu = (CPU){0}; cpu.r[1] = MENU; cpu.r[4] = STACK;
    M32(STACK) = 0x885611; MF32(STACK + 4) = value; M32(STACK + 8) = 0;
    f_87F6E0(&cpu);
    assert(calls == (unsigned)(!!first.name + !!second.name));
    assert(!lock_count && !cpu.top && cpu.r[4] == STACK + 12);
    assert(get_option(BASE, 0) == value && get_option(BASE, 1) == height && MF32(ROW + 0x12C) == value);
    assert(!memcmp(MEM + POSITIONS, expected, size()) && !memcmp(MEM + POSITIONS, predicted, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);
    if (!up.record) assert(!memcmp(expected, initial, size()));
}

int main(int argc, char **argv) {
    assert(argc == 4);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    vertices = (unsigned)atoi(argv[1]); num_records = (unsigned)atoi(argv[2]); compressed = atoi(argv[3]) != 0;
    assert(vertices && vertices <= MAX && num_records && num_records < 176);
    MEM = calloc(1, EXTENT); assert(MEM);
    setup();
    M32(0x12593A8) = 2; M32(0x12593AC) = SHORT_NAME; M32(0x12593B0) = LONG_NAME;
    M32(ROW + 0x120) = 0;
    const Step none = {0};
    const float values[] = {-0.75f, 0.375f};
    for (unsigned i = 0; i < 2; ++i) {
        float value = values[i];
        Step step = {value < 0 ? DOWN : UP, fabsf(value)};
        fresh();
        adjust_length(value, step, none);
        if (vertices == MAX) assert(memcmp(initial, expected, size()));
        float changed[3 * MAX];
        memcpy(changed, expected, size());
        uint32_t target = length_roundtrip(BASE, finish_face_update(), value, height);
        float restored = get_option(target, 0);
        assert(!memcmp(&value, &restored, 4) && get_option(target, 1) == height);
        fresh();
        adjust_length(restored, step, none);
        assert(!memcmp(changed, expected, size()));
    }
    adjust_length(-0.5f, (Step){UP, -0.375f}, (Step){DOWN, 0.5f});
    adjust_length(0.75f, (Step){DOWN, -0.5f}, (Step){UP, 0.75f});
    adjust_length(0.75f, none, none);
    adjust_length(0, (Step){UP, -0.75f}, none);
    assert(get_option(length_roundtrip(BASE, finish_face_update(), 0, height), 0) == 0);
    printf("%u %u\n", down.record ? M32(down.record + 0x18) : 0, up.record ? M32(up.record + 0x18) : 0);
    free(MEM); return 0;
}
#endif
