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
typedef float Positions[ECE_VERTEX_IDS][3];
static Positions base, reference;

static void check_projection(const EceSlotVertices *v) {
    Positions result;
    assert(v->vertex_num == ECE_VERTEX_IDS && v->records == 147 && v->nonzero == 147);
    memcpy(result, base, sizeof result);
    unsigned changed = 0;
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        EceVertexOffset d = v->offset[i];
        const int delta[] = {d.x, d.y, d.z};
        for (unsigned k = 0; k < 3; ++k)
            if (delta[k]) result[i][k] = (float)(base[i][k] + delta[k] / 100.0);
        bool moved = memcmp(base[i], result[i], sizeof result[i]) != 0;
        assert(moved == d.present);
        changed += moved;
    }
    assert(!memcmp(reference, result, sizeof result) && changed == 147);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    static char input[ECE_VERTEX_SLOT_LIMIT + 1];
    EceSlotVertices result;
    uint8_t before[sizeof result];
    memset(&result, 0xA5, sizeof result);
    memcpy(before, &result, sizeof before);
    assert(ece_slot_vertices(NULL, 1, &result) == ECE_VERTEX_MALFORMED);
    assert(ece_slot_vertices("x", 1, NULL) == ECE_VERTEX_MALFORMED);
    assert(ece_slot_vertices("x", SIZE_MAX, &result) == ECE_VERTEX_TOO_LARGE);
    bool project = argc == 2 && !strcmp(argv[1], "--verify-projection");
    assert(argc == 1 || project);
    if (project) {
        assert(fread(base, 1, sizeof base, stdin) == sizeof base);
        assert(fread(reference, 1, sizeof reference, stdin) == sizeof reference);
    }
    size_t n = fread(input, 1, sizeof input, stdin);
    assert(!ferror(stdin));
    EceVertexStatus s = ece_slot_vertices(input, n, &result);
    if (project) {
        assert(s == ECE_VERTEX_OK);
        check_projection(&result);
        return 0;
    }
    if (s != ECE_VERTEX_OK) {
        assert(!memcmp(before, &result, sizeof before));
        printf("%d\n", (int)s);
        return 0;
    }
    /* Compare every offset with the independent Python reference without
     * printing or writing a user's vertex data. FNV-1a over explicit bytes. */
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        EceVertexOffset d = result.offset[i];
        if (!d.present) { assert(!d.x && !d.y && !d.z); continue; }
        uint8_t bytes[] = {(uint8_t)i, (uint8_t)(i >> 8), (uint8_t)d.x, (uint8_t)d.y, (uint8_t)d.z};
        for (unsigned k = 0; k < sizeof bytes; ++k)
            hash = (hash ^ bytes[k]) * UINT64_C(1099511628211);
    }
    printf("0 %u %u %" PRIu32 " %u %u %" PRIu64 "\n", (unsigned)result.vertex_num,
           (unsigned)result.picker, result.cheek_argb, (unsigned)result.records, (unsigned)result.nonzero, hash);
    return 0;
}
