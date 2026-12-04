/* SPDX-License-Identifier: GPL-3.0-only
 * The lookup and vertex apply are pinned stock bodies. The lease, observed
 * actor/scene backing and guest memory exist only in this PC fixture. */
#define main nose_fixture_main
#include "test_ece_nose_vertices.c"
#undef main
#include "ece_vertex_record.h"
#include "ece_vertex_visit.h"
#include "PcGuestEceEdit.h"
#include "rt.h"
bool skyrim_ece_nose_commit_notify(CPU *c, enum SkyrimEceCommitEvent event, uint32_t menu, SkyrimEceCommit *op) {
    (void)c;(void)event;(void)menu;(void)op;abort(); /* owning world dispatcher tested separately */
}
bool test_vertex_scratch(CPU *,const SkyrimEceVertexTarget *,float,const int16_t *,unsigned,bool *);

enum { TYPE33 = 0x2D500, USER_RECORD = 0x33800, USER_DELTAS = 0x48000 };
enum { QUALIFIED, NO_LEASE, WRONG_ACTOR, WRONG_FACE, WRONG_GEOMETRY, WRONG_NAME, WRONG_RECORD,
       WRONG_PART, WRONG_TRI, WRONG_MODEL, WRONG_CPU, WRONG_COUNT, ALIASED, REPEATED, ORDINARY };

static EceVertexVisit lease;
static Morph shared, edited;

static void prepare_edited_record(void) {
    EceSlotVertices slot = {.vertex_num = vertices, .version_two = true};
    slot.offset[0] = (EceVertexOffset){true, 127, -51, 0};
    if (vertices==996 || vertices==898) {
        slot.offset[887] = (EceVertexOffset){true, 0, -127, 25};
        EceVertexRecord result;
        assert(ece_vertex_record_encode(&slot, vertices==996?ECE_VERTEX_MODEL_FEMALE:ECE_VERTEX_MODEL_MALE,
                                        &result) == ECE_VERTEX_OK);
        edited.scale = result.scale;
        memcpy(edited.raw,result.delta,sizeof edited.raw);
    } else {
        /* Independent dense record for an actual auxiliary topology. */
        edited.scale = 0.0125f;
        edited.raw[0] = -76;
        edited.raw[(vertices-1)*3+2] = 93;
    }
    edited.record = USER_RECORD;
    for (unsigned i = 0; i < vertices; ++i) edited.keep[i] = true;
    M32(USER_RECORD) = TYPE33;
    M32(USER_RECORD + 8) = USER_DELTAS;
    M32(USER_RECORD + 0xC) = M32(USER_RECORD + 0x10) = 3 * vertices;
    MF32(USER_RECORD + 0x14) = edited.scale;
    M32(USER_RECORD + 0x18) = M32(USER_RECORD + 0x1C) = vertices;
    memcpy(MEM + USER_DELTAS, edited.raw, 6 * vertices);
}

static void begin_call(unsigned test) {
    lease = (EceVertexVisit){.cpu = test == WRONG_CPU ? NULL : &cpu,
        .actor = test == WRONG_ACTOR ? ACTOR + 4 : ACTOR, .face = test == WRONG_FACE ? FACE + 4 : FACE,
        .part = test == WRONG_PART ? PART + 4 : PART, .geometry = test == WRONG_GEOMETRY ? GEOM + 4 : GEOM,
        .model_data = test == WRONG_MODEL ? MESH + 4 : MESH, .tri = test == WRONG_TRI ? TRI + 4 : TRI,
        .name = TYPE33, .record = test == WRONG_RECORD ? down.record : shared.record,
        .replacement = test == ALIASED ? shared.record : USER_RECORD,
        .vertices = test == WRONG_COUNT ? vertices - 1 : vertices};
}

static void run_call(unsigned test, bool qualifies, uint32_t name) {
    const Morph saved_down = down;
    up = test == ORDINARY ? shared : qualifies ? edited : (Morph){0};
    if (test == WRONG_NAME) down.record = 0;  /* expect clean selector failure */
    const bool consumed_before = lease.consumed;
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());
    steps[0] = (Step){name, 1.0f};
    calls = 0;
    cpu = (CPU){0};
    cpu.r[1] = MANAGER;
    cpu.r[4] = STACK;
    M32(SCRATCH) = name;
    M32(STACK + 4) = FACE;
    M32(STACK + 8) = PART;
    M32(STACK + 12) = SCRATCH;
    MF32(STACK + 16) = 1.0f;
    if (test == ORDINARY) f_5A4070(&cpu);
    else ece_vertex_visit_part(&cpu, test == NO_LEASE ? NULL : &lease);
    down = saved_down;
    assert(cpu.r[4] == STACK + 20 && !cpu.top && !lock_count && calls == 1);
    assert(lease.consumed == (qualifies || consumed_before));
    assert(M32(MODEL + 4) == 1 && M32(GEOM + 4) == 1 && M32(ENTRY) == 1 && M32(MESH + 4) == 1);
    assert(!memcmp(MEM + POSITIONS, expected, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);
    if (qualifies) {
        for (unsigned i = 0; i < vertices; ++i) {
            bool moved = memcmp(MEM + POSITIONS + 12*i, initial + 3*i, 12) != 0;
            assert(moved == (i == 0 || i == ((vertices==996 || vertices==898) ? 887u : vertices-1)));
        }
    }
}

int main(int argc, char **argv) {
    assert(argc == 4);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    vertices = (unsigned)atoi(argv[1]);
    num_records = (unsigned)atoi(argv[2]);
    assert(vertices && vertices<=MAX && num_records>=2 && num_records<176);
    compressed = atoi(argv[3]) != 0;
    MEM = calloc(1, GUEST_TEB_BASE + 0x4000u);
    assert(MEM);
    setup();
    shared = up;
    assert(shared.record == RECORDS + 36 * (num_records-1));
    memcpy(MEM + TYPE33, "NoseType33", sizeof "NoseType33");
    M32(shared.record) = TYPE33;
    memcpy(initial, original_tri, size());
    prepare_edited_record();

    /* Include the entire private model, lookup table and both original
     * signed-record buffers in the invariant, including reference counts. */
    uint8_t resources[USER_RECORD - MODEL], deltas[USER_DELTAS - DELTAS];
    memcpy(resources, MEM + MODEL, sizeof resources);
    memcpy(deltas, MEM + DELTAS, sizeof deltas);
    for (unsigned test = QUALIFIED; test <= ALIASED; ++test) {
        begin_call(test);
        run_call(test, test == QUALIFIED, test == WRONG_NAME ? DOWN : TYPE33);
        assert(!memcmp(resources, MEM + MODEL, sizeof resources));
        assert(!memcmp(deltas, MEM + DELTAS, sizeof deltas));
    }
    begin_call(REPEATED);
    run_call(REPEATED, true, TYPE33);
    run_call(REPEATED, false, TYPE33);
    run_call(ORDINARY, false, TYPE33);
    assert(!memcmp(resources, MEM + MODEL, sizeof resources));
    assert(!memcmp(deltas, MEM + DELTAS, sizeof deltas));
    /* Run the actual app scratch adapter and verify CPU/stack restoration. */
    uint32_t sp = GUEST_STACK_BASE + GUEST_STACK_SIZE - 64;
    cpu.fs_base = GUEST_TEB_BASE;
    cpu.r[4] = sp;
    M32(GUEST_TEB_BASE+8) = GUEST_STACK_BASE;
    M32(GUEST_TEB_BASE+4) = GUEST_STACK_BASE+GUEST_STACK_SIZE;
    SkyrimEceVertexTarget t = {ACTOR, FACE, PART, GEOM, MESH, TRI, shared.record, TYPE33};
    memset(MEM+sp,0xCC,32);
    up = edited;
    memcpy(expected,initial,size());
    memcpy(MEM+POSITIONS,initial,size());
    calls=0;
    const CPU before=cpu;
    bool consumed=false;
    assert(test_vertex_scratch(&cpu,&t,edited.scale,edited.raw,vertices,&consumed) && consumed && calls==1);
    assert(!memcmp(&cpu,&before,sizeof cpu));
    for (unsigned i=0;i<32;++i) assert(M8(sp+i)==0xCC);
    for (unsigned i=1;i<=vertices*6+56;++i) assert(!M8(sp-i));
    assert(!memcmp(resources,MEM+MODEL,sizeof resources) && !memcmp(deltas,MEM+DELTAS,sizeof deltas));
    /* The stock implementation rounds record.scale * caller weight to
     * binary32 before applying triples. A signed record scale removes a
     * named slider without negating INT16_MIN from the source TRI. */
    up.scale=-edited.scale;
    memcpy(expected,MEM+POSITIONS,size());
    calls=0;
    assert(test_vertex_scratch(&cpu,&t,-edited.scale,edited.raw,vertices,&consumed) && consumed && calls==1);
    assert(!memcmp(&cpu,&before,sizeof cpu) && !memcmp(expected,MEM+POSITIONS,size()));
    M32(GUEST_TEB_BASE+4) = sp - 4;
    assert(!test_vertex_scratch(&cpu,&t,edited.scale,edited.raw,vertices,&consumed) && !consumed && calls==1);
    free(MEM);
    return 0;
}
