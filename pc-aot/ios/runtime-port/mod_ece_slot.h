/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { SKYRIM_ECE_SLOT_LIMIT = 1024 * 1024 };

typedef enum {
    SKYRIM_ECE_SLOT_OK,
    SKYRIM_ECE_SLOT_TOO_LARGE,
    SKYRIM_ECE_SLOT_MALFORMED,
    SKYRIM_ECE_SLOT_NO_NOSE_HEIGHT,
    SKYRIM_ECE_SLOT_BAD_NOSE_HEIGHT,
    SKYRIM_ECE_SLOT_UNSUPPORTED_VERSION,
    SKYRIM_ECE_SLOT_FIELD_ABSENT,
    SKYRIM_ECE_SLOT_BAD_EDIT,
    SKYRIM_ECE_SLOT_SHORT_BUFFER
} SkyrimEceSlotStatus;

/* Read-only correspondence between the default human ECE 1.59 slider
 * definitions and the signed fields of the original player face. Other
 * positive-ID rows are counted without claiming they can be applied. */
enum { SKYRIM_ECE_STOCK_FIELDS = 18 };
typedef struct {
    uint32_t present, other_rows;
    float value[SKYRIM_ECE_STOCK_FIELDS];
} SkyrimEceStockFace;
/* Create a new standard-only slot for the verified current recipient.
 * Source values are in TESNPC option order. Only an exact binary32 round trip
 * of all 18 values succeeds. Output is written atomically, excluding NUL. */
enum { SKYRIM_ECE_NORD_SLOT_CAPACITY = 512 };
SkyrimEceSlotStatus skyrim_ece_slot_from_stock(uint32_t race, bool female, const float *values, size_t count,
                                               char *output, size_t capacity, size_t *length);
SkyrimEceSlotStatus skyrim_ece_nord_slot_from_stock(bool female, const float *values, size_t count,
                                                    char *output, size_t capacity, size_t *length);
unsigned skyrim_ece_slot_field_id(unsigned index);
SkyrimEceSlotStatus skyrim_ece_slot_face_preview(const char *slot, size_t length, SkyrimEceStockFace *out);

/* Byte ranges belong to the immutable input. Both released formats expose the raw number recorded in the file.
 * Unique numeric tokens in [-1,1] can be edited without rescaling the original field. */
typedef struct {
    size_t offset, length;
    float value;
    bool editable, readable;
} SkyrimEceSlotToken;
SkyrimEceSlotStatus skyrim_ece_slot_tokens_scaled(const char *slot,size_t length,int (*index_for_id)(unsigned),
        SkyrimEceSlotToken *tokens,unsigned count,unsigned scale,bool *limited);
SkyrimEceSlotStatus skyrim_ece_slot_tokens(const char *slot, size_t length, int (*index_for_id)(unsigned),
                                          SkyrimEceSlotToken *tokens, unsigned count);

/* Make a separate preset from a validated source. changed is a mask of field
 * indices present in both the source and values; unselected values are ignored.
 * Each changed normalized value must be finite and in [-1, 1]. Only the
 * selected numeric tokens are replaced. An already equal value, including
 * its zero sign, retains its original spelling. New tokens use six decimal
 * places in the scale of the original row (1.5 multiplier in legacy rows).
 * The decoded value can differ from the request by up to 0.0000008.
 *
 * With output == NULL and capacity == 0, returns the exact byte length. A
 * second call with a separate buffer writes that many bytes without a NUL.
 * Source and destination must stay disjoint and stable during each call.
 * On any error neither output nor result_length is changed. */
SkyrimEceSlotStatus skyrim_ece_slot_edit(const char *slot, size_t length, const SkyrimEceStockFace *values,
                                       uint32_t changed, char *output, size_t capacity, size_t *result_length);

/* Read the raw signed NoseUpDown value (ID 12) of an ECE LE face slot.
 * The caller retains the source. The output is written only on success.
 * The optional race comment is a display name. The slot does not identify a
 * race FormID, sex, or active guest receiver. Check those and the slider
 * limits independently before applying. */
SkyrimEceSlotStatus skyrim_ece_slot_read_nose_height(const char *slot, size_t length, float *out);

/* Translate the ECE 1.59 default NoseUpDown coefficient to the stock
 * signed slider range. An exact version 2.0 marker applies to rows that
 * follow it. A legacy row uses the original 1.5 multiplier before clamp.
 * Accepts the released fixed-decimal representation, with up to six
 * fractional digits. An explicit unknown version is rejected.
 * The caller must validate the active race, morph resources and slider. */
SkyrimEceSlotStatus skyrim_ece_slot_stock_nose_height(const char *slot, size_t length, float *out);

#ifdef __cplusplus
}
#endif
