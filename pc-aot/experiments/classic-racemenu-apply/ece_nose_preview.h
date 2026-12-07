/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_nose_witness.h"

/* The displacement fixture can model the four larger stock beast heads.
 * The installed host retains its independent witness and buffer limits. */
#ifdef ECE_TEST_BEAST_HEADS
enum { ECE_NOSE_MAX_VERTICES = 1356 };
#else
enum { ECE_NOSE_MAX_VERTICES = 996 };
#endif

typedef enum {
    ECE_SIGN_UNKNOWN, ECE_SIGN_VERIFIED_ABSENT, ECE_SIGN_PRESENT
} EceSignState;
typedef struct { EceSignState state; uint32_t address; } EceSignedRecord;

/* Offline prediction. Confirm absence only after checking the complete
 * record table of the specific source part. A failed resource lookup
 * is UNKNOWN. PRESENT requires a readable ordinary record when used.
 * No guest writes. On failure the caller's positions are unchanged. */
bool ece_signed_pair_preview(EceNoseRead read, void *context, EceSignedRecord negative,
                             EceSignedRecord positive, uint16_t vertices,
                             float old_value, float new_value, float *positions);

/* Stock signed slider, ordinary records only. positions is a PRIVATE
 * array of vertices * 3 floats in stock extra-data order. Returns a
 * prediction in that array, leaving it intact on failure. Both records
 * may be zero only for an independently proven no-morph accessory. */
bool ece_nose_preview(EceNoseRead read, void *context, uint32_t down_record, uint32_t up_record,
                      uint16_t vertices, float old_value, float new_value, float *positions);
