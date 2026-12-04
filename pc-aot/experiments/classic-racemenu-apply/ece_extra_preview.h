/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdbool.h>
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
    ECE_EXTRA_NO_PAIR, ECE_EXTRA_AMBIGUOUS, ECE_EXTRA_UNSUPPORTED, ECE_EXTRA_MALFORMED, ECE_EXTRA_MESH,
    ECE_EXTRA_NO_VALUE, ECE_EXTRA_ORDER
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

enum { ECE_EXTRA_COVERED = 29, ECE_EXTRA_SLOT_LIMIT = 1024 * 1024, ECE_EXTRA_ROWS = 4096 };
extern const uint16_t ece_extra_covered[ECE_EXTRA_COVERED];

typedef struct {
    uint16_t vertices, moved, selected, selected_nonzero, omitted, omitted_nonzero, unsupported, unsupported_nonzero;
} EceExtraSummary;

/* Request an explicit, strictly ascending subset of ece_extra_covered.
 * Slot order may vary. Every selected ID must occur exactly once and
 * resolve to a distinct validated CME pair, even at zero. Require plain
 * decimal rows and version 2.0 or legacy. These IDs have no legacy factor.
 * Omitted counts other covered IDs in the slot. Unsupported includes
 * stock sliders, negative IDs and all other settings outside the 29.
 *
 * Mathematical composition only. Add dense deltas in ID order, then
 * add the base shape once. This does not establish the DLL's ordering,
 * combination with other settings, or the rendered face. The same
 * ownership, precision and all-or-nothing guarantees as above apply. */
EceExtraStatus ece_extra_subset_preview(const EceExtraInput *input, EceExtraBytes slot,
                                        const uint16_t *ids, size_t count, double *xyz, size_t xyz_count,
                                        EceExtraSummary *summary);

/* Separate projection of HumanRaces face pairs onto the standard head.
 * These groups describe the verified default INI and six TRIs only.
 * Group membership does not verify bytes or imply a live race match.
 * A selectable ID belongs to one of the first four groups. */
enum { ECE_HUMAN_PAIRS = 67, ECE_EXTRA_NAMED_MAX = 106 };
typedef struct {
    unsigned id;
    char label[ECE_EXTRA_NAME];
    const uint8_t *triples[2];
    float scale[2];
    unsigned known_sides; /* Negative bit 0, positive bit 1. Known NULL is a no-op. */
} EceNamedPair;
/* Ordered records borrow the already authenticated, immutable input bytes.
 * Each unavailable or ambiguous pair has null triples. Retain all input
 * buffers until the returned bank is retired. */
EceExtraStatus ece_extra_named_bank(const EceExtraInput *,unsigned vertices,EceNamedPair out[ECE_HUMAN_PAIRS]);
EceExtraStatus ece_extra_named_part_bank(const EceExtraInput *, unsigned sources, bool female,
                                        unsigned vertices, EceNamedPair out[ECE_HUMAN_PAIRS]);
/* The full signed part map reads the authenticated INI once. IDs must be
 * ascending; a missing/sex-inapplicable row has an empty label. */
EceExtraStatus ece_extra_full_part_bank(const EceExtraInput *,unsigned sources,bool female,unsigned vertices,
                                       const unsigned *ids,unsigned count,EceNamedPair *out);
typedef enum {
    ECE_HUMAN_CME, ECE_HUMAN_ECE, ECE_HUMAN_RANS, ECE_HUMAN_ECE_CME,
    ECE_HUMAN_STOCK, ECE_HUMAN_DUPLICATE, ECE_HUMAN_ONE_SIDED, ECE_HUMAN_ABSENT,
    ECE_HUMAN_OTHER_TYPE, ECE_HUMAN_UNKNOWN, ECE_HUMAN_NEGATIVE, ECE_HUMAN_GROUPS
} EceHumanGroup;
EceHumanGroup ece_extra_human_group(int id);

typedef struct {
    EceExtraSummary total;
    /* Every slot row, including unselected and unsupported settings. */
    uint16_t rows[ECE_HUMAN_GROUPS], nonzero[ECE_HUMAN_GROUPS];
} EceHumanSummary;

/* Same explicit selection, ordering, bounds and atomic outputs as above.
 * ECE and RANs use slightly different base positions and UVs from the
 * standard head. Require identical ordered triangles and verify point
 * correspondence before projecting their deltas. No UV or base offsets
 * are transferred. Requires independent authentication of all input files,
 * including the INI that identifies the negative and positive records.
 * This is not a prediction of the complete appearance of any race. */
EceExtraStatus ece_extra_human_preview(const EceExtraInput *input, EceExtraBytes slot,
                                       const uint16_t *ids, size_t count, double *xyz, size_t xyz_count,
                                       EceHumanSummary *summary);
