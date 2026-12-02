/* SPDX-License-Identifier: GPL-3.0-only
 * The lifted slider, part traversal, TRI selector, group compressor, named
 * extra-data lookup and vertex loop are original bodies. Scene/resource and
 * renderer backing are authored. No game memory or external file is written. */
#include "funcs_exe.h"
#include "lift_prelude.h"
#include "ece_nose_preview.h"
#include "mod_ece_slot.h"

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

enum {
    PLAYER = 0x1B2E8E4, EXTENT = 0x1C00000, ACTOR = 0x20000, BASE = 0x21000,
    FACE = 0x22000, MENU = 0x23000, MORPHS = 0x24000, ROWS = 0x25000, ROW = 0x26000,
    LIST = 0x27000, PART = 0x28000, MODEL = 0x29000, CACHE = 0x29100, ENTRY = 0x29200,
    GEOM = 0x2A000, MESH = 0x2A100, EXTRA_LIST = 0x2A200, EXTRA = 0x2A300,
    VTABLE = 0x2B000, PATH = 0x2C004, OTHER_NAME = 0x2D000, MANAGER = 0x2E000,
    TRI = 0x30000, TABLE = 0x30100, INDICES = 0x30200, RECORDS = 0x31000,
    DELTAS = 0x40000, POSITIONS = 0x50000, MESH_POSITIONS = 0x60000,
    SCRATCH = 0x70000, RUN_BYTES = 0x70200, STACK = 0x80000,
    DOWN = 0x10A53D4, UP = 0x10A53CC, EXTRA_KEY = 0x1B1DF24, MAX = ECE_NOSE_MAX_VERTICES,
    TEB = 0x90000, TLS_SLOTS = 0x91000, THREAD_DATA = 0x92000, SAVES = 0x93000, CHANGES = 0x94000,
    MARK_NPC = 0x55B970, NPC_VTABLE = 0x10A5964, SAVE_SERVICE = 0x1B2E38C,
    GET_FACE = 1, BY_NAME, CAST, GET_PATH, INCREMENT, DECREMENT, NO_EXTRA_SCENE
};

uint8_t *MEM;
static CPU cpu;
static unsigned vertices, num_records, calls, lock_count;
static bool compressed, too_short;
static uint32_t recorded_flags;
static unsigned marks, refreshes;
static bool mark_accepted;
static float original_tri[3 * MAX];
typedef struct {
    uint32_t record;
    float scale;
    int16_t raw[MAX * 3];
    bool keep[MAX];
} Morph;
static Morph down, up;
static float initial[MAX * 3], expected[MAX * 3], predicted[MAX * 3];
typedef struct { uint32_t name; float weight; } Step;
static Step steps[2];

static size_t size(void) { return vertices * 3 * sizeof(float); }

static bool guest_read(void *context, uint32_t at, void *out, size_t length) {
    assert(context == MEM);
    if (at < 0x10000 || at >= EXTENT || length > EXTENT - at) return false;
    memcpy(out, MEM + at, length);
    return true;
}

void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    const uint32_t arg = M32(c->r[4] + 4);
    switch (target) {
        case MARK_NPC:
            assert(c->r[1] == BASE && M32(c->r[4]) == 0x87EE0B && arg == 0x800 && !marks);
            ++marks;
            f_55B970(c);
            mark_accepted = (uint8_t)c->r[0] != 0;
            return;
        case NO_EXTRA_SCENE:
            assert(c->r[1] == ACTOR + 0x20 && !M32(arg));
            c->r[0] = 0; c->r[4] += 4;
            break;
        case GET_FACE: assert(c->r[1] == ACTOR); c->r[0] = FACE; break;
        case BY_NAME: assert(c->r[1] == FACE && arg == PART + 0x94); c->r[0] = GEOM; c->r[4] += 4; break;
        case CAST: assert(c->r[1] == GEOM); c->r[0] = GEOM; break;
        case GET_PATH: assert(c->r[1] == PART + 0x1C || c->r[1] == PART + 0x78); c->r[0] = PATH; break;
        case INCREMENT: c->r[0] = ++M32(arg); c->r[4] += 4; break;
        case DECREMENT: assert(M32(arg) > 1); c->r[0] = --M32(arg); c->r[4] += 4; break;
        default: abort();
    }
    c->r[4] += 4;
}

void f_44D240(CPU *c) { assert(c->r[1] == ACTOR); c->r[0] = BASE; c->r[4] += 4; }
void f_5681C0(CPU *c) { assert(c->r[1] == BASE); c->r[0] = 0; c->r[4] += 4; }
void f_A511C0(CPU *c) {
    uint32_t key = M32(c->r[4] + 4);
    assert(key == UP || key == DOWN);
    M32(c->r[1]) = key; c->r[4] += 8;
}
void f_A511B0(CPU *c) { c->r[4] += 4; }
void f_F531CC(CPU *c) { fpush(c, fabs(MF64(c->r[4] + 4))); c->r[4] += 4; }
void f_F52317(CPU *c) {
    uint32_t sp = c->r[4], length = M32(sp + 16);
    assert(length && length <= 24 && length == M32(sp + 8));
    memmove(MEM + M32(sp + 4), MEM + M32(sp + 12), length);
    c->r[0] = 0; c->r[4] += 4;
}
void f_A4AEE0(CPU *c) { assert(c->r[1] == 0x1B9128C && lock_count == 1); ++lock_count; c->r[4] += 4; }
void f_A4B0F0(CPU *c) { assert(c->r[1] == 0x1B9128C && lock_count == 2); --lock_count; c->r[4] += 4; }

void f_5A3F20(CPU *c) {
    assert(c->r[1] == MANAGER && M32(c->r[4] + 4) == PATH);
    M32(M32(c->r[4] + 12)) = MODEL;
    ++M32(MODEL + 4);
    c->r[4] += 24;
}

void f_5A2B40(CPU *c) {
    const uint32_t sp = c->r[4], frame = sp + 52;
    assert(M32(sp) == 0x5A5BBD && M32(sp + 4) == PATH && M32(M32(sp + 12)) == vertices);
    assert(M32(frame) == 0x5A4133 && M32(frame + 20) == 1); /* Live slider flag. */
    assert(calls < 2 && M32(M32(frame + 4)) == steps[calls].name);
    assert(!memcmp(MEM + frame + 16, &steps[calls].weight, sizeof(float)));
    ++M32(ENTRY);
    M32(M32(sp + 8)) = ENTRY;
    c->r[0] = 0; c->r[4] += 4;
}

void f_AC1010(CPU *c) {
    assert(c->r[1] == MESH && M32(c->r[4] + 4) == 1 && !lock_count);
    ++lock_count; c->r[0] = 1; c->r[4] += 8;
}
void f_AC10B0(CPU *c) {
    assert(c->r[1] == MESH && lock_count == 1);
    M32(M32(c->r[4] + 4)) = MESH_POSITIONS;
    c->r[4] += 8;
}
void f_AC1070(CPU *c) {
    assert(c->r[1] == MESH && lock_count == 1 && calls < 2);
    Step step = steps[calls++];
    const Morph *m = step.name == DOWN ? &down : &up;
    /* BL carries the selector's success, even with insufficient extra-data
     * capacity. Compare every coordinate after each individual visit. */
    assert((uint8_t)c->r[3] == !!m->record);
    if (m->record && !too_short) {
        float factor = (float)((double)m->scale * step.weight);
        for (unsigned i = 0; i < 3 * vertices; ++i)
            if (m->keep[i / 3]) expected[i] = (float)(expected[i] + (double)m->raw[i] * factor);
    }
    assert(!memcmp(MEM + POSITIONS, expected, size()));
    --lock_count; c->r[4] += 8;
}

/* Unexpected dispatch is a failure. In particular, the live slider must
 * never take the flag-zero or the type-one deformation path. */
#define UNEXPECTED(fn) void fn(CPU *c) { (void)c; abort(); }
UNEXPECTED(f_568280) UNEXPECTED(f_5682F0) UNEXPECTED(f_5A7120) UNEXPECTED(f_5A6FF0)
UNEXPECTED(f_5A0660) UNEXPECTED(f_A487B0)
UNEXPECTED(f_44D270) UNEXPECTED(f_4C0CB0) UNEXPECTED(f_87EB90)
float saved_nose_height(uint32_t npc, uint32_t flags);

/* Observe the handoff to the change map and the subsequent actor update.
 * The real menu finish, NPC virtual method and save-service checks run. */
void f_676FA0(CPU *c) {
    assert(c->r[1] == CHANGES && M32(c->r[4] + 4) == 7 && !recorded_flags);
    recorded_flags = M32(c->r[4] + 8);
    c->r[4] += 12;
}
void f_730EE0(CPU *c) {
    assert(marks == 1 && c->r[1] == ACTOR && M32(c->r[4] + 4) == 1);
    ++refreshes;
    c->r[4] += 8;
}

static uint32_t finish_face_update(void) {
    M32(BASE) = NPC_VTABLE; M32(NPC_VTABLE + 0x28) = MARK_NPC; M32(BASE + 0xC) = 7;
    M32(ACTOR + 0x20) = VTABLE; M32(VTABLE + 8) = NO_EXTRA_SCENE;
    M32(TEB + 0x2C) = TLS_SLOTS; M32(0x1BBEB54) = 3; M32(TLS_SLOTS + 12) = THREAD_DATA;
    M32(SAVES + 0x3E8) = CHANGES;
    for (unsigned mode = 0; mode < 5; ++mode) {
        M32(SAVE_SERVICE) = mode == 0 ? 0 : SAVES;
        M8(THREAD_DATA + 0x334) = mode == 1;
        M8(SAVES + 0x3F0) = mode == 2;
        M32(BASE + 8) = mode == 3 ? 0x4000 : 0;
        marks = refreshes = recorded_flags = 0;
        mark_accepted = false;
        cpu = (CPU){0};
        cpu.fs_base = TEB; cpu.r[1] = MENU; cpu.r[4] = STACK;
        M32(STACK) = 0x8859BB;
        f_87EDF0(&cpu);
        assert(cpu.r[4] == STACK + 4 && marks == 1 && refreshes == 1);
        assert(mark_accepted == (mode == 4) && recorded_flags == (mode == 4 ? 0x800u : 0u));
    }
    return recorded_flags;
}

static void load_morph(Morph *m, uint32_t record, uint32_t raw) {
    m->record = record;
    assert(fread(&m->scale, sizeof(float), 1, stdin) == 1 && m->scale > 0);
    assert(fread(m->raw, 6, vertices, stdin) == vertices);
    /* Independent reference over the original signed inputs. The stock
     * compressor discards an entire group only if all 12 components are
     * below threshold. The last incomplete group is always retained. */
    unsigned count = 0;
    for (unsigned i = 0; i < vertices; i += 4) {
        bool keep = !compressed || vertices - i < 4;
        for (unsigned j = 3 * i; j < 3 * (i + 4) && !keep; ++j)
            keep = fabsf((float)((double)m->raw[j] * m->scale)) >= 0.01f;
        for (unsigned j = i; j < i + 4 && j < vertices; ++j) {
            m->keep[j] = keep;
            count += keep;
        }
    }
    memcpy(MEM + raw, m->raw, 6 * vertices);
    M32(record + 8) = raw;
    MF32(record + 0x14) = m->scale;
    M32(record + 0x18) = M32(record + 0x1C) = vertices;
    if (compressed) {
        cpu = (CPU){0}; cpu.r[4] = STACK;
        M32(SCRATCH + 4) = raw; M32(SCRATCH + 20) = RUN_BYTES;
        M32(STACK + 4) = SCRATCH; M32(STACK + 8) = vertices;
        M32(STACK + 12) = SCRATCH + 16;
        M32(STACK + 16) = record + 0x18; M32(STACK + 20) = record + 0x20;
        MF32(STACK + 24) = m->scale;
        f_AEDF80(&cpu);
        assert(cpu.r[4] == STACK + 4 && !cpu.top);
    }
    const unsigned runs = M32(record + 0x20);
    assert(M32(record + 0x18) == count && runs <= vertices / 4);
    /* f_AEE570 appends the run bytes after the packed triples, rounding the
     * allocation and used length up to whole 16-bit words. */
    memcpy(MEM + raw + 6 * count, MEM + RUN_BYTES, runs);
    M32(record + 0x0C) = M32(record + 0x10) = 3 * count + (runs + 1) / 2;
}

static void setup(void) {
    M32(PLAYER) = ACTOR;
    M32(ACTOR) = M32(FACE) = M32(GEOM) = M32(PART + 0x1C) = M32(PART + 0x78) = VTABLE;
    M32(VTABLE + 0x184) = GET_FACE; M32(VTABLE + 0x9C) = BY_NAME;
    M32(VTABLE + 0x20) = CAST; M32(VTABLE + 0x10) = GET_PATH;
    M32(PART + 0x20) = M32(PART + 0x7C) = PATH;
    M32(PATH - 4) = 1;
    M32(BASE + 0x15C) = MORPHS; M32(BASE + 0x14C) = LIST; M8(BASE + 0x150) = 1; M32(LIST) = PART;
    M32(MENU + 0xF4) = 1; M32(MENU + 0xCC) = ROWS;  /* female descriptor table */
    M32(ROWS + 4) = ROW; M32(ROW + 0x120) = 1;
    M32(0x12E3538) = MANAGER; M32(0x106B150) = INCREMENT; M32(0x106B154) = DECREMENT;
    MF32(0x107A304) = FLT_MAX; MF32(0x1183144) = 0.01f; MF32(0x1077A14) = -1.0f;
    M32(0x12593B4) = 2; M32(0x12593B8) = DOWN; M32(0x12593BC) = UP;
    M32(MODEL + 8) = CACHE; M32(CACHE + 0x10) = M32(ENTRY + 0x2C) = TRI;
    M32(MODEL + 4) = M32(GEOM + 4) = M32(MESH + 4) = M32(ENTRY) = 1;
    M32(GEOM + 0xB0) = MESH; M16(MESH + 8) = vertices;
    M32(GEOM + 0x10) = EXTRA_LIST; M16(GEOM + 0x14) = 1; M32(EXTRA_LIST) = EXTRA;
    M32(EXTRA_KEY) = M32(EXTRA + 8) = OTHER_NAME; M32(EXTRA + 0xC) = POSITIONS;
    M32(EXTRA + 0x14) = vertices;
    M32(TRI + 8) = TABLE; M32(TABLE) = RECORDS; M32(TABLE + 8) = num_records;
    M32(TRI + 0x44) = INDICES; M32(TRI + 0x48) = num_records;
    for (unsigned i = 0; i < num_records; ++i) {
        uint32_t record = RECORDS + 36 * i;
        int kind = getchar();
        assert(kind >= 0 && kind <= 2);
        M8(INDICES + i) = i;
        M32(record) = kind == 2 ? UP : kind == 1 ? DOWN : OTHER_NAME + 4 * (i + 1);
        if (kind) load_morph(kind == 2 ? &up : &down, record, DELTAS + 0x2000 * kind);
    }
    assert(fread(original_tri, 1, size(), stdin) == size());
    assert(getchar() == EOF && !!up.record == !!down.record);
    for (unsigned i = 0; i < vertices * 3; ++i)
        initial[i] = (float)((int)(i % 173) - 86) * 0.0078125f;
    memcpy(MEM + MESH_POSITIONS, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(expected, initial, size());
    M32(POSITIONS - 4) = M32(POSITIONS + size()) = 0xfeed1234;
}

static void slider(float value, Step first, Step second) {
    float old = MF32(MORPHS + 4);
    memcpy(predicted, MEM + POSITIONS, size());
    if (!too_short) assert(ece_nose_preview(guest_read, MEM, down.record, up.record,
                                             vertices, old, value, predicted));
    steps[0] = first; steps[1] = second; calls = 0;
    cpu = (CPU){0}; cpu.r[1] = MENU; cpu.r[4] = STACK;
    M32(STACK) = 0x885611; MF32(STACK + 4) = value; M32(STACK + 8) = 0;
    f_87F6E0(&cpu);
    assert(!lock_count && !cpu.top && cpu.r[4] == STACK + 12);
    assert(MF32(MORPHS + 4) == value && MF32(ROW + 0x12C) == value);
    assert(calls == (unsigned)(!!first.name + !!second.name));
    assert(!memcmp(MEM + POSITIONS, expected, size()) && !memcmp(MEM + POSITIONS, predicted, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);
}

/* Each optional preset starts with the original file's vertex array in
 * private memory. This tests the standard slider only, not the slot's
 * race, custom deformations or other face settings. */
static void check_slot(const char *path) {
    FILE *file = fopen(path, "rb");
    char *slot = malloc(SKYRIM_ECE_SLOT_LIMIT + 1);
    assert(file && slot);
    size_t n = fread(slot, 1, SKYRIM_ECE_SLOT_LIMIT + 1, file);
    assert(feof(file) && !ferror(file) && fclose(file) == 0);
    float value;
    assert(skyrim_ece_slot_stock_nose_height(slot, n, &value) == SKYRIM_ECE_SLOT_OK);
    free(slot);
    assert(fabsf(value) > 0.01f);
    memcpy(initial, original_tri, size());
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());
    MF32(MORPHS + 4) = MF32(ROW + 0x12C) = 0.0f;
    slider(value, (Step){value > 0 ? UP : DOWN, fabsf(value)}, (Step){0});
    if (vertices == MAX) assert(memcmp(expected, initial, size()));
    if (!up.record) assert(!memcmp(expected, initial, size()));
    /* Project the stock FaceMorphs change record directly from the edited
     * NPC. Replay on a clean shape so rounding from an inverse slider
     * movement cannot mask a mismatch. This is not the full load path. */
    float changed[3 * MAX];
    memcpy(changed, MEM + POSITIONS, size());
    float restored = saved_nose_height(BASE, finish_face_update());
    assert(!memcmp(&restored, &value, sizeof value));
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(expected, initial, size());
    MF32(MORPHS + 4) = MF32(ROW + 0x12C) = 0.0f;
    slider(restored, (Step){restored > 0 ? UP : DOWN, fabsf(restored)}, (Step){0});
    assert(!memcmp(changed, MEM + POSITIONS, size()));
}

int main(int argc, char **argv) {
    assert(argc == 4 || argc == 7);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    vertices = (unsigned)atoi(argv[1]); num_records = (unsigned)atoi(argv[2]); compressed = atoi(argv[3]) != 0;
    assert(vertices && vertices <= MAX && num_records && num_records < 176);
    MEM = calloc(1, EXTENT); assert(MEM);
    setup();
    const Step none = {0};
    slider(0.75f, (Step){UP, 0.75f}, none);
    assert(!!memcmp(initial, expected, size()) == !!up.record);
    slider(0.75f, none, none);
    slider(0.0f, (Step){UP, -0.75f}, none);
    unsigned rounded = 0;
    for (unsigned i = 0; i < vertices * 3; ++i) rounded += initial[i] != expected[i];
    slider(-0.375f, (Step){DOWN, 0.375f}, none);
    slider(-0.75f, (Step){DOWN, 0.375f}, none);
    slider(0.25f, (Step){DOWN, -0.75f}, (Step){UP, 0.25f});
    slider(-0.5f, (Step){UP, -0.25f}, (Step){DOWN, 0.5f});
    slider(0.0f, (Step){DOWN, -0.5f}, none);
    slider(0.0f, (Step){UP, -0.0f}, none);
    slider(0.01f, none, none);
    slider(-0.005f, (Step){UP, -0.01f}, none);
    slider(0.0f, (Step){DOWN, -0.005f}, none);
    const float above = nextafterf(0.01f, 1.0f);
    slider(-above, (Step){DOWN, above}, none);
    slider(1.0f, (Step){DOWN, -above}, (Step){UP, 1.0f});
    slider(-1.0f, (Step){UP, -1.0f}, (Step){DOWN, 1.0f});
    slider(-0.125f, (Step){DOWN, -0.875f}, none);
    slider(0.0f, (Step){DOWN, -0.125f}, none);
    too_short = true;
    M32(EXTRA + 0x14) = vertices - 1;
    slider(0.75f, (Step){UP, 0.75f}, none);
    too_short = false;
    M32(EXTRA + 0x14) = vertices;
    for (int i = 4; i < argc; ++i) check_slot(argv[i]);
    printf("%u %u %u\n", down.record ? M32(down.record + 0x18) : 0,
           up.record ? M32(up.record + 0x18) : 0, rounded);
    free(MEM);
    return 0;
}
