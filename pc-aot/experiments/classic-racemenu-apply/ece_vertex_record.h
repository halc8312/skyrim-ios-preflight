/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_slot_vertices.h"

typedef struct {
    unsigned vertices;
    float scale;
    int16_t delta[3 * ECE_VERTEX_MODEL_FEMALE];
} EceVertexRecord;

/* Encode the preset's signed hundredths in the uncompressed form of an ECE
 * morph record. The caller authenticates the destination's model and topology.
 * Output is written only after validating every offset. No cache, actor,
 * combined facial sliders or save state participates. */
EceVertexStatus ece_vertex_record_encode(const EceSlotVertices *slot, EceVertexModel model,
                                        EceVertexRecord *out);
