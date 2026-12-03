/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_slot_vertices.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

/* Mathematical projection on a private copy of a pinned model's positions.
 * The Python side authenticates the ESP, model and routes before sending
 * any coordinates. No other geometry, morph or game state participates. */
typedef float Positions[3 * ECE_VERTEX_MODEL_FEMALE];
static Positions base, reference, result;

static void edit(const char *source, size_t size, char **args) {
    EceVertexModel model = (EceVertexModel)atoi(args[0]);
    unsigned vertex = (unsigned)atoi(args[1]);
    int x = atoi(args[2]), y = atoi(args[3]), z = atoi(args[4]);
    size_t needed = SIZE_MAX;
    EceVertexStatus status = ece_slot_vertex_edit(source, size, model, vertex, x, y, z, NULL, 0, &needed);
    printf("%d\n", (int)status);
    if (status != ECE_VERTEX_OK) {
        assert(needed == SIZE_MAX);
        return;
    }
    char *out = malloc(needed);
    assert(out);
    memset(out, 0xA5, needed);
    size_t written = SIZE_MAX;
    assert(ece_slot_vertex_edit(source, size, model, vertex, x, y, z, out, needed-1, &written) ==
           ECE_VERTEX_SHORT_BUFFER);
    assert(written == SIZE_MAX);
    for (size_t i = 0; i < needed; ++i) assert((unsigned char)out[i] == 0xA5);
    assert(ece_slot_vertex_edit(source, size, model, vertex, x, y, z, out, needed, &written) == ECE_VERTEX_OK);
    assert(written == needed);
    assert(fwrite(out, 1, written, stdout) == written);
    free(out);
}

static void edit_batch(const char *source, size_t size, char **args, int count) {
    EceVertexOffset updates[ECE_VERTEX_IDS] = {0};
    for (int i = 0; i < count; ++i, args += 4) {
        unsigned vertex = (unsigned)atoi(args[0]);
        assert(vertex < ECE_VERTEX_IDS);
        updates[vertex] = (EceVertexOffset){true, (int8_t)atoi(args[1]), (int8_t)atoi(args[2]), (int8_t)atoi(args[3])};
    }
    static char out[ECE_VERTEX_SLOT_LIMIT];
    size_t needed = SIZE_MAX, written = SIZE_MAX;
    EceVertexStatus status = ece_slot_vertices_edit(source, size, ECE_VERTEX_MODEL_FEMALE, updates, NULL, 0, &needed);
    printf("%d\n", (int)status);
    if (status != ECE_VERTEX_OK) {
        assert(needed == SIZE_MAX);
        assert(ece_slot_vertices_edit(source, size, ECE_VERTEX_MODEL_FEMALE, updates, out, sizeof out, &written) == status);
        assert(written == SIZE_MAX && out[0] == 0);
        return;
    }
    assert(ece_slot_vertices_edit(source, size, ECE_VERTEX_MODEL_FEMALE, updates, out, needed, &written) == ECE_VERTEX_OK);
    assert(written == needed);
    assert(fwrite(out, 1, written, stdout) == written);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
    assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    static char input[ECE_VERTEX_SLOT_LIMIT + 1];
    if (argc == 7 && !strcmp(argv[1], "--edit")) {
        size_t n = fread(input, 1, sizeof input, stdin);
        assert(!ferror(stdin));
        edit(input, n, argv + 2);
        return 0;
    }
    if (argc > 2 && (argc - 2) % 4 == 0 && !strcmp(argv[1], "--edit-batch")) {
        size_t n = fread(input, 1, sizeof input, stdin);
        assert(!ferror(stdin));
        edit_batch(input, n, argv + 2, (argc - 2) / 4);
        return 0;
    }
    EceSlotVertices edits;
    uint8_t before[sizeof edits];
    memset(&edits, 0xA5, sizeof edits);
    memcpy(before, &edits, sizeof before);
    assert(ece_slot_vertices(NULL, 1, &edits) == ECE_VERTEX_MALFORMED);
    assert(ece_slot_vertices("x", 1, NULL) == ECE_VERTEX_MALFORMED);
    assert(ece_slot_vertices("x", SIZE_MAX, &edits) == ECE_VERTEX_TOO_LARGE);
    bool male_fixture = argc == 2 && !strcmp(argv[1], "--verify-projection");
    bool project = male_fixture || (argc == 2 && !strcmp(argv[1], "--female-projection"));
    EceVertexModel model = male_fixture ? ECE_VERTEX_MODEL_MALE : ECE_VERTEX_MODEL_FEMALE;
    size_t count = 3u * (unsigned)model, extent = count * sizeof(float);
    assert(argc == 1 || project);
    if (project) {
        assert(fread(base, 1, extent, stdin) == extent);
        assert(fread(reference, 1, extent, stdin) == extent);
    }
    size_t n = fread(input, 1, sizeof input, stdin);
    assert(!ferror(stdin));
    if (project) {
        uint16_t moved = UINT16_MAX;
        memset(result, 0xA5, sizeof result);
        EceVertexStatus status = ece_slot_vertex_preview(input, n, model, base, count, result, count, &moved);
        if (status == ECE_VERTEX_OK) {
            assert(!memcmp(reference, result, extent));
            assert(ece_slot_vertices(input, n, &edits) == ECE_VERTEX_OK && edits.version_two);
            uint16_t projected = UINT16_MAX;
            memset(result, 0xA5, sizeof result);
            assert(ece_slot_vertices_project(&edits, model, base, count, result, count, &projected) == ECE_VERTEX_OK);
            assert(projected == moved && !memcmp(reference, result, extent));
            edits.offset[0] = (EceVertexOffset){true, INT8_MIN, 0, 0};
            projected = UINT16_MAX;
            assert(ece_slot_vertices_project(&edits, model, base, count, result, count, &projected) ==
                   ECE_VERTEX_MALFORMED);
            assert(projected == UINT16_MAX && !memcmp(reference, result, extent));
            if (model == ECE_VERTEX_MODEL_FEMALE) {
                edits.offset[0] = (EceVertexOffset){0};
                edits.offset[ECE_VERTEX_FEMALE_EDITABLE] = (EceVertexOffset){true, 1, 0, 0};
                assert(ece_slot_vertices_project(&edits, model, base, count, result, count, &projected) ==
                       ECE_VERTEX_MALFORMED);
                assert(projected == UINT16_MAX && !memcmp(reference, result, extent));
            }
            assert(ece_slot_vertex_preview(input, n, model, base, count, result, count-1, &moved) == ECE_VERTEX_MALFORMED);
            assert(ece_slot_vertex_preview(input, n, model, base, count, base, count, &moved) == ECE_VERTEX_MALFORMED);
            assert(!memcmp(reference, result, extent));
        } else {
            assert(moved == UINT16_MAX);
            for (size_t i = 0; i < extent; ++i) assert(((unsigned char *)result)[i] == 0xA5);
        }
        if (male_fixture) assert(status == ECE_VERTEX_OK && moved == 147);
        else printf("%d %u\n", (int)status, (unsigned)moved);
        return 0;
    }
    EceVertexStatus s = ece_slot_vertices(input, n, &edits);
    if (s != ECE_VERTEX_OK) {
        assert(!memcmp(before, &edits, sizeof before));
        printf("%d\n", (int)s);
        return 0;
    }
    /* Compare every offset with the independent Python reference without
     * printing or writing a user's vertex data. FNV-1a over explicit bytes. */
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        EceVertexOffset d = edits.offset[i];
        if (!d.present) { assert(!d.x && !d.y && !d.z); continue; }
        uint8_t bytes[] = {(uint8_t)i, (uint8_t)(i >> 8), (uint8_t)d.x, (uint8_t)d.y, (uint8_t)d.z};
        for (unsigned k = 0; k < sizeof bytes; ++k)
            hash = (hash ^ bytes[k]) * UINT64_C(1099511628211);
    }
    printf("0 %u %u %" PRIu32 " %u %u %" PRIu64 "\n", (unsigned)edits.vertex_num,
           (unsigned)edits.picker, edits.cheek_argb, (unsigned)edits.records, (unsigned)edits.nonzero, hash);
    return 0;
}
