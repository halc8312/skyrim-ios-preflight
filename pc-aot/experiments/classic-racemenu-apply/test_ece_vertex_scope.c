/* SPDX-License-Identifier: GPL-3.0-only
 * The lookup and vertex apply are pinned stock bodies. The lease, observed
 * actor/scene backing and guest memory exist only in this PC fixture. */
#define main nose_fixture_main
#include "test_ece_nose_vertices.c"
#undef main
#include "ece_vertex_record.h"

enum { TYPE33 = 0x2D500, USER_RECORD = 0x33800, USER_DELTAS = 0x48000 };
enum { QUALIFIED, NO_LEASE, WRONG_ACTOR, WRONG_FACE, WRONG_GEOMETRY, WRONG_NAME, WRONG_RECORD,
       REPEATED };

static struct {
    uint32_t actor, face, geometry, record;
    bool live, consumed;
} lease;
static unsigned substitutions;
static Morph shared, edited;

uint32_t ece_vertex_scope_record(CPU *c, uint32_t tri, uint32_t geometry, uint32_t name,
                                  uint32_t original, uint32_t site, uint32_t live) {
    if (!lease.live || lease.consumed || c != &cpu || lease.actor != ACTOR || M32(PLAYER) != ACTOR ||
        lease.face != FACE || geometry != lease.geometry || geometry != GEOM ||
        site != 0x5A5C79 || live != 1 || lock_count != 1 ||
        name != SCRATCH || M32(name) != TYPE33 || tri != TRI ||
        original != shared.record || original != lease.record || M32(original) != TYPE33 ||
        M32(geometry + 0xB0) != MESH || M16(MESH + 8) != vertices ||
        M32(USER_RECORD + 0x1C) != vertices) return original;
    assert(M32(TRI + 8) == TABLE && M32(TABLE) == RECORDS);
    assert(M32(ENTRY) > 1 && M32(GEOM + 4) > 1 && M32(MESH + 4) > 1);
    lease.consumed = true;
    ++substitutions;
    return USER_RECORD;
}

static void prepare_edited_record(void) {
    EceSlotVertices slot = {.vertex_num = vertices, .version_two = true};
    slot.offset[0] = (EceVertexOffset){true, 127, -51, 0};
    slot.offset[887] = (EceVertexOffset){true, 0, -127, 25};
    EceVertexRecord result;
    assert(ece_vertex_record_encode(&slot, ECE_VERTEX_MODEL_FEMALE, &result) == ECE_VERTEX_OK);
    edited.record = USER_RECORD;
    edited.scale = result.scale;
    memcpy(edited.raw, result.delta, sizeof edited.raw);
    for (unsigned i = 0; i < vertices; ++i) edited.keep[i] = true;
    M32(USER_RECORD) = TYPE33;
    M32(USER_RECORD + 8) = USER_DELTAS;
    M32(USER_RECORD + 0xC) = M32(USER_RECORD + 0x10) = 3 * vertices;
    MF32(USER_RECORD + 0x14) = edited.scale;
    M32(USER_RECORD + 0x18) = M32(USER_RECORD + 0x1C) = vertices;
    memcpy(MEM + USER_DELTAS, edited.raw, 6 * vertices);
}

static void begin_call(unsigned test) {
    lease.live = test != NO_LEASE;
    lease.consumed = false;
    lease.actor = test == WRONG_ACTOR ? ACTOR + 4 : ACTOR;
    lease.face = test == WRONG_FACE ? FACE + 4 : FACE;
    lease.geometry = test == WRONG_GEOMETRY ? GEOM + 4 : GEOM;
    lease.record = test == WRONG_RECORD ? down.record : shared.record;
}

static void run_call(bool qualifies, uint32_t name) {
    up = qualifies ? edited : shared;
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());
    steps[0] = (Step){name, 1.0f};
    calls = substitutions = 0;
    cpu = (CPU){0};
    cpu.r[1] = MANAGER;
    cpu.r[4] = STACK;
    M32(SCRATCH) = name;
    M32(STACK + 4) = FACE;
    M32(STACK + 8) = PART;
    M32(STACK + 12) = SCRATCH;
    MF32(STACK + 16) = 1.0f;
    f_5A4070(&cpu);
    assert(cpu.r[4] == STACK + 20 && !cpu.top && !lock_count && calls == 1);
    assert(substitutions == (unsigned)qualifies);
    assert(M32(MODEL + 4) == 1 && M32(GEOM + 4) == 1 && M32(ENTRY) == 1 && M32(MESH + 4) == 1);
    assert(!memcmp(MEM + POSITIONS, expected, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);
    if (qualifies) {
        for (unsigned i = 0; i < vertices; ++i) {
            bool moved = memcmp(MEM + POSITIONS + 12*i, initial + 3*i, 12) != 0;
            assert(moved == (i == 0 || i == 887));
        }
    }
}

int main(int argc, char **argv) {
    assert(argc == 3);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    vertices = 996;
    num_records = (unsigned)atoi(argv[1]);
    assert(num_records > 123 && num_records < 176);
    compressed = atoi(argv[2]) != 0;
    MEM = calloc(1, EXTENT);
    assert(MEM);
    setup();
    shared = up;
    assert(shared.record == RECORDS + 36 * 123);
    memcpy(MEM + TYPE33, "NoseType33", sizeof "NoseType33");
    M32(shared.record) = TYPE33;
    memcpy(initial, original_tri, size());
    prepare_edited_record();

    /* Include the entire private model, lookup table and both original
     * signed-record buffers in the invariant, including reference counts. */
    uint8_t resources[USER_RECORD - MODEL], deltas[USER_DELTAS - DELTAS];
    memcpy(resources, MEM + MODEL, sizeof resources);
    memcpy(deltas, MEM + DELTAS, sizeof deltas);
    for (unsigned test = QUALIFIED; test <= WRONG_RECORD; ++test) {
        begin_call(test);
        run_call(test == QUALIFIED, test == WRONG_NAME ? DOWN : TYPE33);
        assert(!memcmp(resources, MEM + MODEL, sizeof resources));
        assert(!memcmp(deltas, MEM + DELTAS, sizeof deltas));
    }
    begin_call(REPEATED);
    run_call(true, TYPE33);
    run_call(false, TYPE33);
    assert(!memcmp(resources, MEM + MODEL, sizeof resources));
    assert(!memcmp(deltas, MEM + DELTAS, sizeof deltas));
    free(MEM);
    return 0;
}
