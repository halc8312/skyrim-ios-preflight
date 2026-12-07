/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_slot.h"
#include "mod_ece_race.h"
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

enum { NOSE_HEIGHT_ID = 12, SLOT_LINE_LIMIT = 1024, NUMBER_LIMIT = 64, ECE_FRACTION_DIGITS = 6 };

typedef struct {
    const char *next, *end;
} SlotText;

typedef struct {
    SlotText number;
    size_t line_length;
    unsigned index;
    bool legacy;
} StockRow;

typedef struct {
    StockRow row[SKYRIM_ECE_STOCK_FIELDS];
    unsigned count;
} StockRows;

static void skip_space(SlotText *text) {
    while (text->next < text->end && (*text->next == ' ' || *text->next == '\t')) ++text->next;
}

static bool same_text(SlotText text, const char *literal) {
    const size_t length = (size_t)(text.end - text.next);
    return strlen(literal) == length && !memcmp(text.next, literal, length);
}

static bool digit(SlotText text) {
    return text.next < text.end && *text.next >= '0' && *text.next <= '9';
}

static bool read_row_id(SlotText *line, unsigned *id, bool *negative) {
    *id = 0;
    *negative = line->next < line->end && *line->next == '-';
    if (*negative || (line->next < line->end && *line->next == '+')) ++line->next;
    if (!digit(*line)) return false;
    do {
        unsigned unit = (unsigned)(*line->next++ - '0');
        if (*id > (UINT_MAX - unit) / 10) return false;
        *id = *id * 10 + unit;
    } while (digit(*line));
    skip_space(line);
    if (line->next == line->end || *line->next != ',') return false;
    ++line->next;
    skip_space(line);
    return true;
}

/* The bundled presets use ASCII fixed decimals. Reading that grammar
 * directly keeps the input independent of the host's decimal separator. */
static bool read_value(SlotText line, unsigned precision, double *value) {
    if ((size_t)(line.end - line.next) > NUMBER_LIMIT) return false;
    const bool negative = line.next < line.end && *line.next == '-';
    if (negative || (line.next < line.end && *line.next == '+')) ++line.next;
    if (!digit(line)) return false;
    double amount = 0;
    do { amount = amount * 10 + (*line.next++ - '0'); } while (digit(line));
    if (line.next < line.end && *line.next == '.') {
        ++line.next;
        if (!digit(line)) return false;
        double place = 0.1;
        do {
            if (!precision) return false;
            --precision;
            /* Round the digit product to binary64 before adding it, also on
             * targets with fused multiply-add. The save comparator mirrors
             * these two operations for twelve-decimal values near a midpoint. */
            volatile double scaled_digit = (*line.next++ - '0') * place;
            amount += scaled_digit;
            place *= 0.1;
        } while (digit(line));
    }
    if (line.next != line.end) return false;
    *value = negative ? -amount : amount;
    return true;
}

static const unsigned char face_ids[SKYRIM_ECE_STOCK_FIELDS] = {
    13,12,15,14,16,17,18,28,29,35,36,37,39,40,41,42,43,30
};
unsigned skyrim_ece_slot_field_id(unsigned index) {
    return index < SKYRIM_ECE_STOCK_FIELDS ? face_ids[index] : 0;
}
static unsigned face_index(unsigned id) {
    for (unsigned i=0;i<SKYRIM_ECE_STOCK_FIELDS;++i) if (face_ids[i]==id) return i;
    return SKYRIM_ECE_STOCK_FIELDS;
}
static float converted(double x,bool stock,bool legacy) {
    if (stock && legacy) x *= 1.5;
    if (stock && x < -1) x = -1;
    if (stock && x > 1) x = 1;
    return (float)x;
}
typedef struct {
    int (*index_for_id)(unsigned);
    SkyrimEceSlotToken *tokens;
    unsigned count,scale;
    bool limited;
} TokenQuery;

static SkyrimEceSlotStatus read_values(const char *slot, size_t length, bool stock,
                                       float *out, SkyrimEceStockFace *face, StockRows *rows, TokenQuery *query) {
    const char *origin = slot;
    SkyrimEceStockFace parsed = {0};
    if (length > SKYRIM_ECE_SLOT_LIMIT) return SKYRIM_ECE_SLOT_TOO_LARGE;
    if (!slot || !length || (!out && !face) || memchr(slot, '\0', length)) return SKYRIM_ECE_SLOT_MALFORMED;

    const char *end = slot + length;
    if (length >= 3 && !memcmp(slot, "\xef\xbb\xbf", 3)) slot += 3;
    bool header = false, pairs = false, found = false;
    bool legacy = true, saw_row = false;
    float nose_height = 0;
    while (slot < end) {
        const char *newline = memchr(slot, '\n', (size_t)(end - slot));
        const char *line_end = newline ? newline : end;
        const size_t line_length = (size_t)(line_end - slot);
        if (line_length > SLOT_LINE_LIMIT) return SKYRIM_ECE_SLOT_MALFORMED;
        SlotText line = {slot, line_end};
        slot = newline ? newline + 1 : end;
        skip_space(&line);
        while (line.next < line.end &&
               (line.end[-1] == '\r' || line.end[-1] == ' ' || line.end[-1] == '\t')) --line.end;
        if (line.next == line.end) continue;
        if (!header) {
            if (!same_text(line, "# CharacterMakingExtender face data")) return SKYRIM_ECE_SLOT_MALFORMED;
            header = true;
            continue;
        }
        if (*line.next == '#') {
            if (stock && same_text(line, "# version: 2.0")) {
                if (query && (saw_row || !legacy)) return SKYRIM_ECE_SLOT_UNSUPPORTED_VERSION;
                legacy = false;
            } else if (stock && (size_t)(line.end - line.next) >= sizeof("# version:") - 1 &&
                       !memcmp(line.next, "# version:", sizeof("# version:") - 1)) {
                return SKYRIM_ECE_SLOT_UNSUPPORTED_VERSION;
            }
            if (same_text(line, "# 'uniqueID, value' pair")) {
                if (pairs) return SKYRIM_ECE_SLOT_MALFORMED;
                pairs = true;
            }
            continue;
        }
        unsigned id;
        bool negative;
        if (!pairs || !read_row_id(&line, &id, &negative)) return SKYRIM_ECE_SLOT_MALFORMED;
        saw_row=true;
        const bool nose = !negative && id == NOSE_HEIGHT_ID;
        const unsigned index=face && !negative ? face_index(id) : SKYRIM_ECE_STOCK_FIELDS;
        const bool known=index<SKYRIM_ECE_STOCK_FIELDS;
        double value;
        if (!read_value(line, face && known ? 12u : stock && nose ? ECE_FRACTION_DIGITS : NUMBER_LIMIT, &value))
            return nose ? SKYRIM_ECE_SLOT_BAD_NOSE_HEIGHT : SKYRIM_ECE_SLOT_MALFORMED;
        if (query && !negative) {
            if(id==99998 && value==0) query->limited=true;
            int key = query->index_for_id(id);
            if (key >= 0 && (unsigned)key < query->count) {
                SkyrimEceSlotToken *t = &query->tokens[key];
                if (t->length) { t->editable=false; t->readable=false; }
                else {
                    bool bounded=value>=-(double)query->scale && value<=query->scale;
                    bool readable=value>=-2. && value<=2.;
                    *t=(SkyrimEceSlotToken){(size_t)(line.next-origin),(size_t)(line.end-line.next),
                                            readable ? (float)value : 0, bounded, readable};
                }
            }
        }
        if (known) {
            uint32_t bit=UINT32_C(1)<<index;
            if ((parsed.present & bit) || value < -1e6 || value > 1e6)
                return nose ? SKYRIM_ECE_SLOT_BAD_NOSE_HEIGHT : SKYRIM_ECE_SLOT_MALFORMED;
            parsed.present |= bit;
            parsed.value[index]=converted(value,true,legacy);
            if (rows) rows->row[rows->count++] = (StockRow){line, line_length, index, legacy};
        } else if (face && !negative && id) {
            ++parsed.other_rows;
        }
        if (nose) {
            if (found || value < -1e6 || value > 1e6) return SKYRIM_ECE_SLOT_BAD_NOSE_HEIGHT;
            nose_height = converted(value,stock,legacy);
            found = true;
        }
    }
    if (!pairs) return SKYRIM_ECE_SLOT_MALFORMED;
    if (face) *face=parsed;
    else {
        if (!found) return SKYRIM_ECE_SLOT_NO_NOSE_HEIGHT;
        *out=nose_height;
    }
    return SKYRIM_ECE_SLOT_OK;
}

SkyrimEceSlotStatus skyrim_ece_slot_tokens(const char *slot, size_t length, int (*index_for_id)(unsigned),
                                          SkyrimEceSlotToken *tokens, unsigned count) {
    return skyrim_ece_slot_tokens_scaled(slot,length,index_for_id,tokens,count,1,NULL);
}
SkyrimEceSlotStatus skyrim_ece_slot_tokens_scaled(const char *slot,size_t length,int (*index_for_id)(unsigned),
        SkyrimEceSlotToken *tokens,unsigned count,unsigned scale,bool *limited) {
    if(scale!=1 && scale!=2) return SKYRIM_ECE_SLOT_BAD_EDIT;
    if (!index_for_id || !tokens || !count || count>256) return SKYRIM_ECE_SLOT_BAD_EDIT;
    memset(tokens,0,count*sizeof *tokens);
    TokenQuery query={index_for_id,tokens,count,scale,false};
    SkyrimEceStockFace stock;
    SkyrimEceSlotStatus result=read_values(slot,length,true,NULL,&stock,NULL,&query);
    if (result!=SKYRIM_ECE_SLOT_OK) memset(tokens,0,count*sizeof *tokens);
    else if(query.limited) {
        for(unsigned i=0;i<count;++i) if(tokens[i].value< -1.f || tokens[i].value>1.f) tokens[i].editable=false;
    }
    if(limited) *limited=query.limited;
    return result;
}

SkyrimEceSlotStatus skyrim_ece_slot_read_nose_height(const char *slot, size_t length, float *out) {
    return read_values(slot, length, false, out, NULL, NULL, NULL);
}

SkyrimEceSlotStatus skyrim_ece_slot_stock_nose_height(const char *slot, size_t length, float *out) {
    return read_values(slot, length, true, out, NULL, NULL, NULL);
}

SkyrimEceSlotStatus skyrim_ece_slot_face_preview(const char *slot,size_t length,SkyrimEceStockFace *out) {
    return read_values(slot,length,true,NULL,out,NULL,NULL);
}

typedef struct {
    SlotText original;
    char replacement[sizeof("-1.000000") - 1];
    size_t length;
} StockEdit;

static size_t write_stock_number(float value, bool legacy, char *text) {
    double magnitude = value;
    size_t at = 0;
    if (signbit(value)) {
        text[at++] = '-';
        magnitude = -magnitude;
    }
    if (legacy) magnitude /= 1.5;
    const unsigned millionths = (unsigned)(magnitude * 1000000.0 + 0.5);
    text[at++] = (char)('0' + millionths / 1000000u);
    text[at++] = '.';
    for (unsigned place = 100000u; place; place /= 10u)
        text[at++] = (char)('0' + millionths / place % 10u);
    return at;
}

static bool overlaps(const void *a, size_t a_length, const void *b, size_t b_length) {
    const uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return a_length && b_length && (x <= y ? y - x < a_length : x - y < b_length);
}

SkyrimEceSlotStatus skyrim_ece_slot_edit(const char *slot, size_t length, const SkyrimEceStockFace *values,
                                       uint32_t changed, char *output, size_t capacity, size_t *result_length) {
    const uint32_t valid_fields = (UINT32_C(1) << SKYRIM_ECE_STOCK_FIELDS) - 1;
    if (!values || !result_length || (!output && capacity) || (changed & ~valid_fields))
        return SKYRIM_ECE_SLOT_BAD_EDIT;
    if (overlaps(result_length, sizeof *result_length, slot, length) ||
        overlaps(result_length, sizeof *result_length, values, sizeof *values))
        return SKYRIM_ECE_SLOT_BAD_EDIT;

    SkyrimEceStockFace source;
    StockRows rows = {0};
    SkyrimEceSlotStatus status = read_values(slot, length, true, NULL, &source, &rows,NULL);
    if (status != SKYRIM_ECE_SLOT_OK) return status;
    if (changed & ~(source.present & values->present)) return SKYRIM_ECE_SLOT_FIELD_ABSENT;

    StockEdit edits[SKYRIM_ECE_STOCK_FIELDS];
    unsigned count = 0;
    size_t needed = length;
    for (unsigned i = 0; i < rows.count; ++i) {
        StockRow row = rows.row[i];
        if (!(changed & (UINT32_C(1) << row.index))) continue;
        const float value = values->value[row.index], old = source.value[row.index];
        if (!(value >= -1.0f && value <= 1.0f)) return SKYRIM_ECE_SLOT_BAD_EDIT;
        if (value == old && signbit(value) == signbit(old)) continue;
        StockEdit *edit = &edits[count++];
        edit->original = row.number;
        edit->length = write_stock_number(value, row.legacy, edit->replacement);
        const size_t original_length = (size_t)(row.number.end - row.number.next);
        if (row.line_length - original_length + edit->length > SLOT_LINE_LIMIT)
            return SKYRIM_ECE_SLOT_TOO_LARGE;
        needed = needed - original_length + edit->length;
    }
    if (needed > SKYRIM_ECE_SLOT_LIMIT) return SKYRIM_ECE_SLOT_TOO_LARGE;
    if (output) {
        if (capacity < needed) return SKYRIM_ECE_SLOT_SHORT_BUFFER;
        if (overlaps(output, needed, slot, length) || overlaps(output, needed, values, sizeof *values) ||
            overlaps(output, needed, result_length, sizeof *result_length)) return SKYRIM_ECE_SLOT_BAD_EDIT;
        char *dest = output;
        const char *from = slot;
        for (unsigned i = 0; i < count; ++i) {
            const StockEdit *edit = &edits[i];
            size_t prefix = (size_t)(edit->original.next - from);
            memcpy(dest, from, prefix);
            dest += prefix;
            memcpy(dest, edit->replacement, edit->length);
            dest += edit->length;
            from = edit->original.end;
        }
        memcpy(dest, from, (size_t)(slot + length - from));
    }
    *result_length = needed;
    return SKYRIM_ECE_SLOT_OK;
}

SkyrimEceSlotStatus skyrim_ece_slot_from_stock(uint32_t race, bool female, const float *values, size_t count,
                                               char *output, size_t capacity, size_t *length) {
    const char *editor_id = skyrim_racemenu_recipient_edid(race);
    if (!editor_id) return SKYRIM_ECE_SLOT_BAD_EDIT;
    char slot[SKYRIM_ECE_NORD_SLOT_CAPACITY];
    int header = snprintf(slot, sizeof slot,
        "# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n"
        "# SkyrimIOS race: %s\n# SkyrimIOS sex: %u\n", editor_id, female ? 1u : 0u);
    if (header < 0 || (size_t)header >= sizeof slot) return SKYRIM_ECE_SLOT_SHORT_BUFFER;
    size_t used = (size_t)header;
    if (!values || count != SKYRIM_ECE_STOCK_FIELDS || !output || !length ||
        overlaps(values, count * sizeof *values, output, capacity) ||
        overlaps(values, count * sizeof *values, length, sizeof *length) ||
        overlaps(output, capacity, length, sizeof *length)) return SKYRIM_ECE_SLOT_BAD_EDIT;
    for (unsigned i = 0; i < count; ++i) {
        float value = values[i];
        if (!(value >= -1 && value <= 1)) return SKYRIM_ECE_SLOT_BAD_EDIT;
        unsigned long long scaled = (unsigned long long)(fabs((double)value) * 1e12 + 0.5);
        int added = snprintf(slot + used, sizeof slot - used, "%u,%s%llu.%012llu",
                             skyrim_ece_slot_field_id(i), signbit(value) ? "-" : "",
                             scaled / 1000000000000ull, scaled % 1000000000000ull);
        if (added <= 0 || (size_t)added + 1 >= sizeof slot - used) return SKYRIM_ECE_SLOT_SHORT_BUFFER;
        used += (size_t)added;
        while (slot[used - 1] == '0' && slot[used - 2] != '.') --used;
        slot[used++] = '\n';
    }
    SkyrimEceStockFace decoded;
    if (skyrim_ece_slot_face_preview(slot, used, &decoded) != SKYRIM_ECE_SLOT_OK ||
        decoded.present != (1u << SKYRIM_ECE_STOCK_FIELDS) - 1 ||
        memcmp(values, decoded.value, sizeof decoded.value)) return SKYRIM_ECE_SLOT_BAD_EDIT;
    if (capacity < used) return SKYRIM_ECE_SLOT_SHORT_BUFFER;
    memcpy(output, slot, used);
    *length = used;
    return SKYRIM_ECE_SLOT_OK;
}

SkyrimEceSlotStatus skyrim_ece_nord_slot_from_stock(bool female, const float *values, size_t count,
                                                    char *output, size_t capacity, size_t *length) {
    return skyrim_ece_slot_from_stock(0x13746, female, values, count, output, capacity, length);
}
