/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Read-only subset of ECE LE 1.59 with the default human slider and
 * commonTri_vertexList definitions. Mesh size alone cannot identify the
 * actor, sex, race or an actual mesh. This interface performs no edits. */
enum { ECE_VERTEX_SLOT_LIMIT = 1024 * 1024, ECE_VERTEX_IDS = 898 };

typedef struct {
    bool present;
    int8_t x, y, z; /* Signed hundredths added after model-specific lookup. */
} EceVertexOffset;

typedef struct {
    /* Zero unless the slot declares a model size (-800). Positive 800
     * indexes the picker list, whose order differs from mesh vertex IDs. */
    uint16_t vertex_num, picker;
    uint16_t records, nonzero;
    /* Positive extendColor only, for cheek slider 19. Zero means absent. */
    uint32_t cheek_argb;
    EceVertexOffset offset[ECE_VERTEX_IDS]; /* Indexed by main model vertex ID. */
} EceSlotVertices;

typedef enum {
    ECE_VERTEX_OK,
    ECE_VERTEX_MALFORMED,
    ECE_VERTEX_UNSUPPORTED,
    ECE_VERTEX_TOO_LARGE,
    ECE_VERTEX_MODEL_MISMATCH
} EceVertexStatus;

/* Recognizes signed metadata in version 2.0 files. Legacy positive rows
 * can report an empty selection. Unknown negative IDs and other models
 * are unsupported. On failure out remains unchanged. */
EceVertexStatus ece_slot_vertices(const char *slot, size_t size, EceSlotVertices *out);

typedef enum { ECE_VERTEX_MODEL_MALE = 898, ECE_VERTEX_MODEL_FEMALE = 996 } EceVertexModel;

/* Apply an ECE 1.59 slot's signed vertex offsets to a PRIVATE copy of
 * authenticated mesh positions. The caller verifies that the source is
 * the correct model and has the correct vertex order. Model size or the
 * slot's race comment alone does not prove this.
 *
 * The input component count must exactly match model * 3. The output
 * buffer may be larger. Source, output and moved must be disjoint. An
 * explicit slot declaration for this model is required. The 996 model
 * has 888 editable vertices; the remaining 108 are copied bit-for-bit.
 * moved counts vertices with a changed coordinate. On failure
 * no output is modified. This routine does not access the game or save. */
EceVertexStatus ece_slot_vertex_preview(const char *slot, size_t slot_size, EceVertexModel model,
                                       const float *base, size_t components,
                                       float *out, size_t capacity, uint16_t *moved);
