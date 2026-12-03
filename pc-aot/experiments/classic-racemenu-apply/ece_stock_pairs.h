/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_nose_preview.h"
#include "ece_tri_lease.h"
#include "PcGuestEceEdit.h"

typedef struct {
    char name[2][64]; /* The first name is negative, the second positive. */
    uint32_t field;   /* FaceMorphs option number, distinct from its menu row. */
} EceStockPair;

/* Resolve distinct signed options from the fixed Classic image. The output
 * follows edit[] order. No intern, resource lookup or guest write occurs. */
bool ece_stock_pairs_read(EceNoseRead read, void *context, const SkyrimEceCommitField *edit,
                          unsigned count, EceStockPair *pairs);

/* Only during the synchronous, retained EceTriLease visit of the six
 * authenticated ECE 1.59 default female parts. The caller owns source
 * verification and rechecks the lease around application. Read the complete
 * ordinary selector table and compare signed coverage for this source.
 * Both functions leave output untouched on failure. A returned address
 * is borrowed for this visit; delta buffers are checked by the predictor. */
bool ece_stock_part_records(EceNoseRead read, void *context, const EceTriLease *lease,
                            const EceStockPair *pairs, unsigned count, EceSignedRecord (*out)[2]);
