/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_stock_part_preview.h"
#include "ece_tri_file.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

enum { FIELDS = SKYRIM_ECE_STOCK_FIELDS, NAME_MAX_BYTES = 63, INI_LIMIT = 65536 };
static const uint32_t all_fields = (UINT32_C(1) << FIELDS) - 1;

typedef struct {
    char name[2][NAME_MAX_BYTES + 1];
    EceTriRecord sign[2];
    int ordinal[2];
} Slider;

static bool overlaps(const void *a, size_t a_bytes, const void *b, size_t b_bytes) {
    if (!a_bytes || !b_bytes) return false;
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x < a_bytes : x - y < b_bytes;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c; }

static bool same_name(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { ++a; ++b; }
    return *a == *b;
}

static char *column(char **rest) {
    char *s = *rest;
    if (!s) return NULL;
    char *end = strchr(s, ',');
    *rest = end ? end + 1 : NULL;
    if (!end) end = s + strlen(s);
    while (s < end && (*s == ' ' || *s == '\t')) ++s;
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) --end;
    *end = 0;
    return s;
}

static bool symbol(const char *s) {
    if (!s || !*s || strlen(s) > NAME_MAX_BYTES) return false;
    for (; *s; ++s) {
        char c = lower(*s);
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

static unsigned stock_field(const char *key) {
    if (!key || !*key) return FIELDS;
    unsigned id = 0;
    for (; *key; ++key) {
        if (*key < '0' || *key > '9' || id > 6553) return FIELDS;
        id = id * 10 + (unsigned)(*key - '0');
    }
    for (unsigned i = 0; i < FIELDS; ++i)
        if (skyrim_ece_slot_field_id(i) == id) return i;
    return FIELDS;
}

static EceStockPreviewStatus read_sliders(const uint8_t *text, size_t n, Slider sliders[FIELDS]) {
    if (!n || n > INI_LIMIT || memchr(text, 0, n)) return ECE_STOCK_PREVIEW_FORMAT;
    size_t pos = n >= 3 && !memcmp(text, "\xef\xbb\xbf", 3) ? 3 : 0;
    uint32_t found = 0;
    while (pos < n) {
        const uint8_t *start = text + pos, *lf = memchr(start, '\n', n-pos);
        size_t len = lf ? (size_t)(lf-start) : n-pos;
        pos += len + (lf != NULL);
        if (len > 1024) return ECE_STOCK_PREVIEW_FORMAT;
        char buf[1025];
        memcpy(buf, start, len);
        buf[len] = 0;
        buf[strcspn(buf, "#;")] = 0;
        char *row = buf;
        const char *label = column(&row);
        unsigned i = stock_field(column(&row));
        if (i == FIELDS) continue;
        const char *type = column(&row), *minus = column(&row), *plus = column(&row);
        uint32_t bit = UINT32_C(1) << i;
        if (!label[0] || !type || strcmp(type, "200") || !symbol(minus) || !symbol(plus) || row)
            return ECE_STOCK_PREVIEW_UNSUPPORTED;
        if (found & bit) {
            /* ECE's Elf INI repeats the same two mouth mappings. A field
             * with conflicting signed names is ambiguous for this part. */
            if (strcmp(minus, sliders[i].name[0]) || strcmp(plus, sliders[i].name[1]))
                return ECE_STOCK_PREVIEW_MISMATCH;
            continue;
        }
        if (same_name(minus, plus)) return ECE_STOCK_PREVIEW_MISMATCH;
        for (unsigned j = 0; j < FIELDS; ++j) {
            if (!(found & (UINT32_C(1) << j))) continue;
            for (unsigned s = 0; s < 2; ++s)
                if (same_name(minus, sliders[j].name[s]) || same_name(plus, sliders[j].name[s]))
                    return ECE_STOCK_PREVIEW_MISMATCH;
        }
        memcpy(sliders[i].name[0], minus, strlen(minus) + 1);
        memcpy(sliders[i].name[1], plus, strlen(plus) + 1);
        sliders[i].ordinal[0] = sliders[i].ordinal[1] = SKYRIM_ECE_MORPH_ABSENT;
        found |= bit;
    }
    return found == all_fields ? ECE_STOCK_PREVIEW_OK : ECE_STOCK_PREVIEW_UNSUPPORTED;
}

static EceStockPreviewStatus read_records(EceTriFile *part, Slider sliders[FIELDS]) {
    const char *seen[256];
    for (unsigned k = 0; k < part->records; ++k) {
        EceTriRecord record;
        if (ece_tri_next(part, &record) != ECE_TRI_OK) return ECE_STOCK_PREVIEW_FORMAT;
        for (unsigned j = 0; j < k; ++j)
            if (same_name(record.name, seen[j])) return ECE_STOCK_PREVIEW_MISMATCH;
        seen[k] = record.name;
        for (unsigned i = 0; i < FIELDS; ++i) {
            for (unsigned s = 0; s < 2; ++s) {
                if (!same_name(record.name, sliders[i].name[s])) continue;
                if (strcmp(record.name, sliders[i].name[s])) return ECE_STOCK_PREVIEW_MISMATCH;
                sliders[i].sign[s] = record;
                sliders[i].ordinal[s] = (int)k;
            }
        }
    }
    return ECE_STOCK_PREVIEW_OK;
}

static bool add_record(EceTriRecord record, float weight, unsigned count, float *xyz) {
    const float scale = (float)((double)weight * record.scale);
    for (unsigned k = 0; k < count; ++k) {
        double next = (double)xyz[k] + (double)ece_tri_i16(record.triples + 2*k) * scale;
        if (fabs(next) > FLT_MAX) return false;
        xyz[k] = (float)next;
    }
    return true;
}

EceStockPreviewStatus ece_stock_part_preview(const SkyrimEcePartInfo *expected,
    const uint8_t *ini, size_t ini_length, const uint8_t *tri, size_t tri_length,
    const SkyrimEceStockFace *face, float *xyz, size_t xyz_capacity,
    uint16_t *indices, size_t index_capacity, EceStockPartSummary *out) {
    if (!expected || !face || !out || !xyz || (!indices && index_capacity) || (face->present & ~all_fields))
        return ECE_STOCK_PREVIEW_INPUT;
    if (!tri || !ini) return ECE_STOCK_PREVIEW_NO_SOURCE;
    EceTriFile part;
    EceTriStatus tri_status = ece_tri_open(tri, tri_length, &part);
    if (tri_status == ECE_TRI_FORMAT) return ECE_STOCK_PREVIEW_FORMAT;
    if (tri_status != ECE_TRI_OK) return ECE_STOCK_PREVIEW_UNSUPPORTED;
    if (part.vertices != expected->vertices || part.records != expected->records ||
        part.vertices > ECE_STOCK_MAX_VERTICES) return ECE_STOCK_PREVIEW_MISMATCH;
    unsigned components = 3 * part.vertices, corners = 3 * part.faces;
    if (xyz_capacity < components || (indices && index_capacity < corners)) return ECE_STOCK_PREVIEW_CAPACITY;
    const size_t xb = sizeof(*xyz)*components, ib = indices ? sizeof(*indices)*corners : 0;
    if (overlaps(xyz, xb, indices, ib) || overlaps(xyz, xb, out, sizeof(*out)) ||
        overlaps(indices, ib, out, sizeof(*out))) return ECE_STOCK_PREVIEW_INPUT;
    const struct { const void *ptr; size_t n; } inputs[] = {
        {tri, tri_length}, {ini, ini_length}, {face, sizeof(*face)}, {expected, sizeof(*expected)}
    };
    for (size_t i = 0; i < sizeof inputs / sizeof *inputs; ++i)
        if (overlaps(xyz, xb, inputs[i].ptr, inputs[i].n) || overlaps(indices, ib, inputs[i].ptr, inputs[i].n) ||
            overlaps(out, sizeof(*out), inputs[i].ptr, inputs[i].n)) return ECE_STOCK_PREVIEW_INPUT;

    Slider sliders[FIELDS] = {0};
    EceStockPreviewStatus status = read_sliders(ini, ini_length, sliders);
    if (status != ECE_STOCK_PREVIEW_OK) return status;
    status = read_records(&part, sliders);
    if (status != ECE_STOCK_PREVIEW_OK) return status;
    unsigned height = stock_field("12");
    if (height == FIELDS || sliders[height].ordinal[0] != expected->nose_down ||
        sliders[height].ordinal[1] != expected->nose_up) return ECE_STOCK_PREVIEW_MISMATCH;

    EceStockPartSummary summary = {
        .vertices = (uint16_t)part.vertices, .triangles = (uint16_t)part.faces,
        .missing = all_fields & ~face->present
    };
    float result[ECE_STOCK_MAX_VERTICES * 3];
    for (unsigned k = 0; k < components; ++k) result[k] = ece_tri_float(part.base + 4*k);
    /* Start at neutral and follow the verified dense stock setter's
     * tolerance and binary32 rounding after EACH visited signed field. */
    for (unsigned i = 0; i < FIELDS; ++i) {
        uint32_t bit = UINT32_C(1) << i;
        if (!(face->present & bit)) continue;
        float value = face->value[i];
        if (!isfinite(value) || fabsf(value) > 1.0f) return ECE_STOCK_PREVIEW_INPUT;
        EceTriRecord record = sliders[i].sign[value >= 0.0f];
        if (fabsf(value) <= 0.01f) {
            summary.deadband |= bit;
            /* A zero target removes the old positive branch even from
             * neutral. Preserve the stock signed-zero behaviour. */
            if (value == 0.0f && record.triples && !add_record(record, -0.0f, components, result))
                return ECE_STOCK_PREVIEW_NUMERIC;
        } else if (!record.triples) {
            summary.absent |= bit;
        } else {
            if (!add_record(record, fabsf(value), components, result)) return ECE_STOCK_PREVIEW_NUMERIC;
            summary.applied |= bit;
        }
    }
    for (unsigned k = 0; k < components; k += 3) {
        if (result[k] != ece_tri_float(part.base + 4*k) || result[k+1] != ece_tri_float(part.base + 4*(k+1)) ||
            result[k+2] != ece_tri_float(part.base + 4*(k+2))) ++summary.moved;
    }
    if (indices)
        for (unsigned k = 0; k < corners; ++k) indices[k] = (uint16_t)ece_tri_u32(part.triangles + 4*k);
    memcpy(xyz, result, xb);
    *out = summary;
    return ECE_STOCK_PREVIEW_OK;
}
