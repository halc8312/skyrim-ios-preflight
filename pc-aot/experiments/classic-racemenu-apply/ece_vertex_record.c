/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_vertex_record.h"

static unsigned magnitude(int component) {
    return (unsigned)(component < 0 ? -component : component);
}

EceVertexStatus ece_vertex_record_encode(const EceSlotVertices *slot, EceVertexModel model,
                                        EceVertexRecord *out) {
    if (!slot || !out) return ECE_VERTEX_MALFORMED;
    if (model != ECE_VERTEX_MODEL_MALE && model != ECE_VERTEX_MODEL_FEMALE) return ECE_VERTEX_UNSUPPORTED;
    if (slot->vertex_num != (unsigned)model) return ECE_VERTEX_MODEL_MISMATCH;
    if (!slot->version_two) return ECE_VERTEX_UNSUPPORTED;

    const unsigned editable = model == ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : ECE_VERTEX_IDS;
    unsigned peak = 0;
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        EceVertexOffset v = slot->offset[i];
        if (!v.present) continue;
        if (i >= editable) return ECE_VERTEX_MALFORMED;
        const unsigned axes[] = {magnitude(v.x), magnitude(v.y), magnitude(v.z)};
        for (unsigned j = 0; j < 3; ++j) {
            if (axes[j] > 127) return ECE_VERTEX_MALFORMED;
            if (peak < axes[j]) peak = axes[j];
        }
    }
    /* ECE rounds the common scale to float before truncating the ratios.
     * A zero edit produces a scale of one rather than dividing by zero. */
    EceVertexRecord record = {.vertices = model, .scale = peak ? (float)((peak / 100.0) / 32767.0) : 1.0f};
    for (unsigned i = 0; i < editable; ++i) {
        EceVertexOffset v = slot->offset[i];
        if (!v.present) continue;
        record.delta[3*i] = (int16_t)((v.x / 100.0) / record.scale);
        record.delta[3*i+1] = (int16_t)((v.y / 100.0) / record.scale);
        record.delta[3*i+2] = (int16_t)((v.z / 100.0) / record.scale);
    }
    *out = record;
    return ECE_VERTEX_OK;
}
