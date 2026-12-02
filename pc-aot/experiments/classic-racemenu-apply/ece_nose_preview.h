/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_nose_witness.h"

enum { ECE_NOSE_MAX_VERTICES = 996 };

/* Stock signed slider, ordinary records only. positions is a PRIVATE
 * array of vertices * 3 floats in stock extra-data order. Returns a
 * prediction in that array, leaving it intact on failure. Both records
 * may be zero only for an independently proven no-morph accessory. */
bool ece_nose_preview(EceNoseRead read, void *context, uint32_t down_record, uint32_t up_record,
                      uint16_t vertices, float old_value, float new_value, float *positions);
