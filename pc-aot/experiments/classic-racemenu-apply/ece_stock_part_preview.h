/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "mod_ece_profile.h"
#include "mod_ece_slot.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { ECE_STOCK_MAX_VERTICES = 996, ECE_STOCK_MAX_TRIANGLES = 4096 };

typedef enum {
    ECE_STOCK_PREVIEW_OK, ECE_STOCK_PREVIEW_INPUT, ECE_STOCK_PREVIEW_NO_SOURCE,
    ECE_STOCK_PREVIEW_FORMAT, ECE_STOCK_PREVIEW_UNSUPPORTED, ECE_STOCK_PREVIEW_MISMATCH,
    ECE_STOCK_PREVIEW_CAPACITY, ECE_STOCK_PREVIEW_NUMERIC
} EceStockPreviewStatus;

typedef struct {
    uint16_t vertices, triangles, moved;
    /* FaceMorphs field masks. A missing preset row contributes no value.
     * Absent refers to a selected direction verified missing in this part.
     * Deadband includes neutral. An applied record may have zero deltas. */
    uint32_t applied, absent, deadband, missing;
} EceStockPartSummary;

/* Reconstruct one part on a copy of its neutral FRTRI003 base in stock
 * FaceMorphs order. Input files must be the independently authenticated
 * default ECE 1.59 human slider INI and female Nord loose CharGen part.
 * expected is from the same successful skyrim_ece_profile_open_part call
 * (or skyrim_ece_profile_head_info for the authenticated standard head).
 * This is a dense-file preview, not a render or a saved character's head.
 *
 * Capacities are numbers of float/uint16_t elements, at most 3 per vertex
 * or triangle. Pass NULL/0 to omit indices. Inputs and outputs must be
 * disjoint and stable until return. All outputs are preserved on failure. */
EceStockPreviewStatus ece_stock_part_preview(const SkyrimEcePartInfo *expected,
    const uint8_t *ini, size_t ini_length, const uint8_t *tri, size_t tri_length,
    const SkyrimEceStockFace *face, float *xyz, size_t xyz_capacity,
    uint16_t *indices, size_t index_capacity, EceStockPartSummary *out);

#ifdef __cplusplus
}
#endif
