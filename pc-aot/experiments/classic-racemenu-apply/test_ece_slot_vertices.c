/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_slot_vertices.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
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

int main(int argc, char **argv) {
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    static char input[ECE_VERTEX_SLOT_LIMIT + 1];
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
