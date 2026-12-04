/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Subset of ECE LE 1.59 with the default human slider and
 * commonTri_vertexList definitions. Mesh size alone cannot identify the
 * actor, sex, race or an actual mesh. These functions never modify a live
 * character or a file on disk. */
enum { ECE_VERTEX_SLOT_LIMIT = 1024 * 1024, ECE_VERTEX_IDS = 898, ECE_VERTEX_FEMALE_EDITABLE = 888 };

typedef struct {
    bool present;
    int8_t x, y, z; /* Signed hundredths added after model-specific lookup. */
} EceVertexOffset;

typedef struct {
    /* Zero unless the slot declares a model size (-800). Positive 800
     * indexes the picker list, whose order differs from mesh vertex IDs. */
    uint16_t vertex_num, picker;
    uint16_t records, nonzero;
    bool version_two;
    /* Positive extendColor only, for cheek slider 19. Zero means absent. */
    uint32_t cheek_argb;
    /* Packed extended color for slider 46 in a .slot. RGB is in the low
     * 24 bits. A black hair override is distinct from a missing row. */
    bool has_hair_color;
    uint32_t hair_color;
    EceVertexOffset offset[ECE_VERTEX_IDS]; /* Indexed by main model vertex ID. */
} EceSlotVertices;

typedef enum {
    ECE_VERTEX_OK,
    ECE_VERTEX_MALFORMED,
    ECE_VERTEX_UNSUPPORTED,
    ECE_VERTEX_TOO_LARGE,
    ECE_VERTEX_MODEL_MISMATCH,
    ECE_VERTEX_SHORT_BUFFER
} EceVertexStatus;

/* Recognizes signed metadata in version 2.0 files. Legacy positive rows
 * can report an empty selection. Unknown negative IDs and other models
 * are unsupported. On failure out remains unchanged. */
EceVertexStatus ece_slot_vertices(const char *slot, size_t size, EceSlotVertices *out);

typedef enum { ECE_VERTEX_MODEL_MALE = 898, ECE_VERTEX_MODEL_FEMALE = 996 } EceVertexModel;

/* Prepare a separate slot with one edited main-model vertex. Only edits to
 * the authenticated model are accepted. The caller must verify vertex order
 * and model identity independently of the declared slot vertex count.
 *
 * XYZ are signed hundredths in [-127, 127]. A version 2.0 slot is required.
 * The existing picker and all other rows are preserved. A missing row is
 * appended if the offset is nonzero. For slots with no vertex metadata
 * yet, the first nonzero edit also appends the model count and picker 0.
 * Pass NULL and zero capacity to query the exact output size.
 * Source, output, and size result must be disjoint. No output is changed on
 * failure. This routine never updates a slot or save on disk. */
EceVertexStatus ece_slot_vertex_edit(const char *slot, size_t size, EceVertexModel model,
                                    unsigned vertex, int x, int y, int z,
                                    char *out, size_t capacity, size_t *result_size);

/* Batch form. Only entries with present=true are requests, including a
 * zero offset to reset a vertex. The array and output must be disjoint. */
EceVertexStatus ece_slot_vertices_edit(const char *slot, size_t size, EceVertexModel model,
                                     const EceVertexOffset updates[ECE_VERTEX_IDS],
                                     char *out, size_t capacity, size_t *result_size);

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

/* The in-memory form accepts a parsed version 2.0 slot and bounded
 * edits to its offset array, using the same rules and disjoint outputs
 * as ece_slot_vertex_preview. The model must be declared explicitly.
 * The file metadata counters are deliberately unused by this operation. */
EceVertexStatus ece_slot_vertices_project(const EceSlotVertices *edits, EceVertexModel model,
                                         const float *base, size_t components,
                                         float *out, size_t capacity, uint16_t *moved);
