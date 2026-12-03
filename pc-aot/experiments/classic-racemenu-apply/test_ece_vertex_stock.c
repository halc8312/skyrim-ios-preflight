/* SPDX-License-Identifier: GPL-3.0-only
 * Reuse the retained resource and model fixture around the original part
 * visitor. Select a distinct named record directly, without a menu setter. */
#define main nose_fixture_main
#include "test_ece_nose_vertices.c"
#undef main
#include "ece_vertex_record.h"

enum { TYPE33 = 0x2D500 };

static void check_encoding(unsigned changed) {
    EceSlotVertices slot = {.vertex_num = vertices, .version_two = true};
    if (changed) {
        slot.offset[0] = (EceVertexOffset){true, 127, -51, 0};
        slot.offset[887] = (EceVertexOffset){true, 0, -127, 25};
    }
    EceVertexRecord encoded;
    assert(ece_vertex_record_encode(&slot, ECE_VERTEX_MODEL_FEMALE, &encoded) == ECE_VERTEX_OK);
    assert(encoded.vertices == vertices && encoded.scale == up.scale);
    assert(!memcmp(encoded.delta, up.raw, sizeof encoded.delta));

    EceVertexRecord expected = encoded;
    slot.offset[888].present = true;
    assert(ece_vertex_record_encode(&slot, ECE_VERTEX_MODEL_FEMALE, &encoded) == ECE_VERTEX_MALFORMED);
    slot.offset[888].present = false;
    slot.offset[0] = (EceVertexOffset){true, -128, 0, 0};
    assert(ece_vertex_record_encode(&slot, ECE_VERTEX_MODEL_FEMALE, &encoded) == ECE_VERTEX_MALFORMED);
    assert(ece_vertex_record_encode(&slot, ECE_VERTEX_MODEL_MALE, &encoded) == ECE_VERTEX_MODEL_MISMATCH);
    assert(!memcmp(encoded.delta, expected.delta, sizeof encoded.delta));
    assert(encoded.vertices == expected.vertices && encoded.scale == expected.scale);
}

int main(int argc, char **argv) {
    assert(argc == 5);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    vertices = (unsigned)atoi(argv[1]);
    num_records = (unsigned)atoi(argv[2]);
    compressed = atoi(argv[3]) != 0;
    unsigned changed = (unsigned)atoi(argv[4]);
    assert(vertices == 996 && num_records > 123 && num_records < 176);

    MEM = calloc(1, EXTENT);
    assert(MEM);
    setup();
    assert(up.record == RECORDS + 36 * 123);
    if (changed != vertices) check_encoding(changed);
    memcpy(MEM + TYPE33, "NoseType33", sizeof "NoseType33");
    M32(up.record) = TYPE33;
    memcpy(initial, original_tri, size());
    memcpy(expected, initial, size());
    memcpy(MEM + POSITIONS, initial, size());
    memcpy(MEM + MESH_POSITIONS, initial, size());

    steps[0] = (Step){TYPE33, 1.0f};
    cpu = (CPU){0};
    cpu.r[1] = MANAGER;
    cpu.r[4] = STACK;
    M32(SCRATCH) = TYPE33;
    M32(STACK + 4) = FACE;
    M32(STACK + 8) = PART;
    M32(STACK + 12) = SCRATCH;
    MF32(STACK + 16) = 1.0f;
    f_5A4070(&cpu);
    assert(cpu.r[4] == STACK + 20);
    assert(!cpu.top);
    assert(calls == 1);
    assert(!lock_count);
    assert(!memcmp(MEM + POSITIONS, expected, size()));
    assert(!memcmp(MEM + MESH_POSITIONS, initial, size()));
    assert(M32(MODEL + 4) == 1 && M32(GEOM + 4) == 1 && M32(ENTRY) == 1);
    assert(M32(POSITIONS - 4) == 0xfeed1234 && M32(POSITIONS + size()) == 0xfeed1234);

    unsigned moved = 0;
    for (unsigned i = 0; i < vertices; ++i) {
        bool differs = memcmp(MEM + POSITIONS + i * 12, initial + i * 3, 12) != 0;
        if (changed != vertices) assert(differs == (changed && (i == 0 || i == 887)));
        moved += differs;
    }
    assert(moved == changed);
    free(MEM);
    return 0;
}
