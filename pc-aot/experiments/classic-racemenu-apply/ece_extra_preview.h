/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Data-only experiment for the 1.59 HumanRaces_Slider.ini female head.
 * Supply immutable, independently verified bytes in the configured order.
 * This does not open resources, prove a deployed winner or touch a guest. */
enum {
    ECE_EXTRA_CHARGEN, ECE_EXTRA_BASE, ECE_EXTRA_CME, ECE_EXTRA_ECE,
    ECE_EXTRA_RANS, ECE_EXTRA_EXPRESSION, ECE_EXTRA_SOURCES
};
enum {
    ECE_EXTRA_NAME = 64, ECE_EXTRA_VERTICES = 1024, ECE_EXTRA_RECORDS = 256,
    ECE_EXTRA_INI_LIMIT = 65536, ECE_EXTRA_TRI_LIMIT = 4 * 1024 * 1024
};
typedef struct { const uint8_t *bytes; size_t length; } EceExtraBytes;
typedef struct { EceExtraBytes ini, head[ECE_EXTRA_SOURCES]; } EceExtraInput;
typedef struct {
    char label[ECE_EXTRA_NAME], left[ECE_EXTRA_NAME], right[ECE_EXTRA_NAME];
    uint16_t vertices, moved, left_record, right_record;
} EceExtraInfo;
typedef enum {
    ECE_EXTRA_OK, ECE_EXTRA_INVALID, ECE_EXTRA_LIMIT, ECE_EXTRA_NO_SLIDER, ECE_EXTRA_NO_SOURCE,
    ECE_EXTRA_NO_PAIR, ECE_EXTRA_AMBIGUOUS, ECE_EXTRA_UNSUPPORTED, ECE_EXTRA_MALFORMED, ECE_EXTRA_MESH
} EceExtraStatus;

/* Continuous type 200, two distinct CME_ names, both uniquely present
 * in CME_HeadFemale.tri. coefficient is a normalized signed value in
 * [-1, 1]. No legacy slot conversion, SliderScale or other slider effects.
 * xyz is a private buffer with room for xyz_count doubles. Returns base
 * positions plus one weighted dense displacement, in original vertex
 * order. OK with moved == 0 means no displacement. Outputs are unchanged
 * on failure. Pass disjoint input and output buffers. Build with IEEE
 * floating-point operations and contraction disabled for reproducibility. */
EceExtraStatus ece_extra_head_preview(const EceExtraInput *input, unsigned id, double coefficient,
                                      double *xyz, size_t xyz_count, EceExtraInfo *info);
