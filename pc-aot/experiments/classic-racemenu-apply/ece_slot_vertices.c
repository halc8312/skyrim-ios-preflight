/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_slot_vertices.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VERTEX_ID_BASE = 10000, LINE_LIMIT = 1024 };

static bool space(char ch) { return ch == ' ' || ch == '\t'; }
static bool digit(char ch) { return ch >= '0' && ch <= '9'; }
static bool equals(const char *begin, const char *end, const char *word) {
    return (size_t)(end - begin) == strlen(word) && !memcmp(begin, word, strlen(word));
}

static bool natural(const char **cursor, const char *end, uint32_t *out) {
    const char *p = *cursor;
    if (p == end || !digit(*p)) return false;
    uint32_t v = 0;
    do {
        uint32_t d = (unsigned)(*p++ - '0');
        if (v > (UINT32_MAX - d) / 10) return false;
        v = v * 10 + d;
    } while (p != end && digit(*p));
    *cursor = p;
    *out = v;
    return true;
}

/* Parse packed values exactly. Passing a 32-bit color through float or
 * rounding fractional offsets into an integer would change the payload. */
static bool number(const char *p, const char *end, bool packed, uint32_t *out) {
    if (p == end || end - p > 64 || (packed && *p == '-')) return false;
    if (*p == '+' || *p == '-') ++p;
    if (!natural(&p, end, out)) return false;
    if (p != end && *p == '.') {
        ++p;
        if (p == end || (packed && end - p > 6)) return false;
        for (; p != end; ++p)
            if (!digit(*p) || (packed && *p != '0')) return false;
    }
    return p == end;
}

typedef struct { const char *begin, *end; size_t line_length; } VertexToken;

static EceVertexStatus parse_slot(const char *slot, size_t size, EceSlotVertices *out,
                                  VertexToken *tokens) {
    if (size > ECE_VERTEX_SLOT_LIMIT) return ECE_VERTEX_TOO_LARGE;
    if (!slot || !size || !out || memchr(slot, 0, size)) return ECE_VERTEX_MALFORMED;
    EceSlotVertices v = {0};
    uint8_t positive[VERTEX_ID_BASE / 8] = {0};
    bool header = false, pairs = false, version = false, rows = false;
    bool picker = false, cheek = false, hair = false;
    const char *end = slot + size;
    if (size >= 3 && !memcmp(slot, "\xef\xbb\xbf", 3)) slot += 3;
    while (slot < end) {
        const char *p = slot, *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        size_t line_length = (size_t)(e - p);
        if (line_length > LINE_LIMIT) return ECE_VERTEX_MALFORMED;
        slot = e < end ? e + 1 : end;
        if (p != e && e[-1] == '\r') --e;
        while (p != e && space(*p)) ++p;
        while (p != e && space(e[-1])) --e;
        if (p == e) continue;
        if (equals(p, e, "# CharacterMakingExtender face data")) {
            if (header) return ECE_VERTEX_MALFORMED;
            header = true;
            continue;
        }
        if (!header) return ECE_VERTEX_MALFORMED;
        if (*p == '#') {
            if (e - p >= 9 && !memcmp(p, "# version", 9)) {
                if (!equals(p, e, "# version: 2.0")) return ECE_VERTEX_UNSUPPORTED;
                if (version || rows) return ECE_VERTEX_MALFORMED;
                version = true;
            } else if (equals(p, e, "# 'uniqueID, value' pair")) {
                if (pairs) return ECE_VERTEX_MALFORMED;
                pairs = true;
            }
            continue;
        }
        rows = true;
        bool negative = *p == '-';
        if (negative || *p == '+') ++p;
        uint32_t id, value;
        if (!pairs || !natural(&p, e, &id) || !id || id > INT32_MAX) return ECE_VERTEX_MALFORMED;
        while (p != e && space(*p)) ++p;
        if (p == e || *p++ != ',') return ECE_VERTEX_MALFORMED;
        while (p != e && space(*p)) ++p;
        bool packed = id == 800 || (negative && (id == 19 || id == 46 || id >= VERTEX_ID_BASE));
        if (!number(p, e, packed, &value)) return ECE_VERTEX_MALFORMED;
        if (packed && !version) return ECE_VERTEX_UNSUPPORTED;

        if (!negative) {
            if (id >= VERTEX_ID_BASE) return ECE_VERTEX_UNSUPPORTED;
            uint8_t bit = (uint8_t)(1u << (id & 7));
            if (positive[id / 8] & bit) return ECE_VERTEX_MALFORMED;
            positive[id / 8] |= bit;
            if (id == 19) cheek = number(p, e, true, &value);
            if (id == 46) hair = number(p, e, true, &value);
            if (id == 800) {
                if (value >= ECE_VERTEX_IDS) return ECE_VERTEX_MALFORMED;
                picker = true;
                v.picker = (uint16_t)value;
            }
        } else if (id == 19) {
            if (!value || v.cheek_argb) return ECE_VERTEX_MALFORMED;
            v.cheek_argb = value;
        } else if (id == 46) {
            if (v.has_hair_color) return ECE_VERTEX_MALFORMED;
            v.has_hair_color = true;
            v.hair_color = value;
        } else if (id == 800) {
            if (!value || v.vertex_num) return ECE_VERTEX_MALFORMED;
            if (value != 898 && value != 996) return ECE_VERTEX_UNSUPPORTED;
            v.vertex_num = (uint16_t)value;
        } else if (id >= VERTEX_ID_BASE) {
            uint32_t index = id - VERTEX_ID_BASE;
            if (index >= ECE_VERTEX_IDS || v.offset[index].present || value > 0xffffff)
                return ECE_VERTEX_MALFORMED;
            /* The menu clamps each component to [-127,127] before biasing. */
            int x = (int)(value >> 16) - 127;
            int y = (int)((value >> 8) & 255) - 127;
            int z = (int)(value & 255) - 127;
            if (x > 127 || y > 127 || z > 127) return ECE_VERTEX_MALFORMED;
            v.offset[index] = (EceVertexOffset){true, (int8_t)x, (int8_t)y, (int8_t)z};
            if (tokens) tokens[index] = (VertexToken){p, e, line_length};
            ++v.records;
            v.nonzero += !!(x || y || z);
        } else return ECE_VERTEX_UNSUPPORTED;
    }
    if (!pairs || !rows || (v.cheek_argb && !cheek) || (v.has_hair_color && !hair) || picker != !!v.vertex_num ||
        (v.records && !picker)) return ECE_VERTEX_MALFORMED;
    /* The released 996-vertex main model exposes only IDs 0..887. */
    if (v.vertex_num == 996) {
        if (v.picker >= ECE_VERTEX_FEMALE_EDITABLE) return ECE_VERTEX_MALFORMED;
        for (unsigned i = ECE_VERTEX_FEMALE_EDITABLE; i < ECE_VERTEX_IDS; ++i)
            if (v.offset[i].present) return ECE_VERTEX_MALFORMED;
    }
    v.version_two = version;
    *out = v;
    return ECE_VERTEX_OK;
}

EceVertexStatus ece_slot_vertices(const char *slot, size_t size, EceSlotVertices *out) {
    return parse_slot(slot, size, out, NULL);
}

static bool overlaps(const void *a, size_t na, const void *b, size_t nb) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y-x < na : x-y < nb;
}

typedef struct {
    size_t prefix, removed, length;
    unsigned vertex;
    char replacement[24];
} VertexReplacement;

static int replacement_order(const void *left, const void *right) {
    const VertexReplacement *a = left, *b = right;
    if (a->prefix != b->prefix) return a->prefix < b->prefix ? -1 : 1;
    return (a->vertex > b->vertex) - (a->vertex < b->vertex);
}

EceVertexStatus ece_slot_vertices_edit(const char *slot, size_t size, EceVertexModel model,
                                     const EceVertexOffset updates[ECE_VERTEX_IDS],
                                     char *out, size_t capacity, size_t *result_size) {
    if (model != ECE_VERTEX_MODEL_MALE && model != ECE_VERTEX_MODEL_FEMALE) return ECE_VERTEX_UNSUPPORTED;
    unsigned limit = model == ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : ECE_VERTEX_IDS;
    if (size > ECE_VERTEX_SLOT_LIMIT) return ECE_VERTEX_TOO_LARGE;
    size_t updates_size = ECE_VERTEX_IDS * sizeof *updates;
    if (!slot || !updates || !result_size || (!out && capacity) ||
        overlaps(slot, size, result_size, sizeof *result_size) ||
        overlaps(updates, updates_size, result_size, sizeof *result_size))
        return ECE_VERTEX_MALFORMED;

    EceSlotVertices edits;
    VertexToken tokens[ECE_VERTEX_IDS] = {0};
    EceVertexStatus status = parse_slot(slot, size, &edits, tokens);
    if (status != ECE_VERTEX_OK) return status;
    if (!edits.version_two) return ECE_VERTEX_UNSUPPORTED;
    if (edits.vertex_num && edits.vertex_num != (unsigned)model) return ECE_VERTEX_MODEL_MISMATCH;

    const char *lf = memchr(slot, '\n', size);
    const char *newline = lf && lf > slot && lf[-1] == '\r' ? "\r\n" : "\n";
    VertexReplacement replacements[ECE_VERTEX_IDS];
    size_t count = 0, needed = size;
    bool appended = false;
    for (unsigned vertex = 0; vertex < ECE_VERTEX_IDS; ++vertex) {
        EceVertexOffset edit = updates[vertex], existing = edits.offset[vertex];
        if (!edit.present) continue;
        if (vertex >= limit || edit.x < -127 || edit.y < -127 || edit.z < -127) return ECE_VERTEX_MALFORMED;
        if (existing.x == edit.x && existing.y == edit.y && existing.z == edit.z) continue;
        unsigned packed = (unsigned)(edit.x + 127) << 16 | (unsigned)(edit.y + 127) << 8 | (unsigned)(edit.z + 127);
        VertexToken token = tokens[vertex];
        VertexReplacement *replacement = &replacements[count++];
        replacement->vertex = vertex;
        int length;
        if (token.begin) {
            replacement->prefix = (size_t)(token.begin - slot);
            replacement->removed = (size_t)(token.end - token.begin);
            length = snprintf(replacement->replacement, sizeof replacement->replacement, "%u", packed);
            if (length < 0 || token.line_length - replacement->removed + (size_t)length > LINE_LIMIT)
                return ECE_VERTEX_MALFORMED;
        } else {
            appended = true;
            replacement->prefix = size;
            replacement->removed = 0;
            length = snprintf(replacement->replacement, sizeof replacement->replacement,
                              "-%u, %u%s", VERTEX_ID_BASE + vertex, packed, newline);
        }
        if (length < 0 || (size_t)length >= sizeof replacement->replacement) return ECE_VERTEX_MALFORMED;
        replacement->length = (size_t)length;
        needed = needed - replacement->removed + replacement->length;
    }

    char append_header[32];
    size_t header_length = 0;
    if (appended) {
        const char *separator = slot[size-1] == '\n' ? "" : newline;
        int length = edits.vertex_num
            ? snprintf(append_header, sizeof append_header, "%s", separator)
            : snprintf(append_header, sizeof append_header, "%s800, 0%s-800, %u%s",
                       separator, newline, (unsigned)model, newline);
        if (length < 0 || (size_t)length >= sizeof append_header) return ECE_VERTEX_MALFORMED;
        header_length = (size_t)length;
        needed += header_length;
    }
    if (needed > ECE_VERTEX_SLOT_LIMIT) return ECE_VERTEX_TOO_LARGE;
    if (out) {
        if (capacity < needed) return ECE_VERTEX_SHORT_BUFFER;
        if (overlaps(slot, size, out, needed) || overlaps(out, needed, result_size, sizeof *result_size) ||
            overlaps(out, needed, updates, updates_size))
            return ECE_VERTEX_MALFORMED;
        qsort(replacements, count, sizeof *replacements, replacement_order);
        size_t read = 0, written = 0, i = 0;
        for (; i < count && replacements[i].prefix < size; ++i) {
            const VertexReplacement *replacement = &replacements[i];
            size_t unchanged = replacement->prefix - read;
            memcpy(out + written, slot + read, unchanged);
            written += unchanged;
            memcpy(out + written, replacement->replacement, replacement->length);
            written += replacement->length;
            read = replacement->prefix + replacement->removed;
        }
        memcpy(out + written, slot + read, size - read);
        written += size - read;
        memcpy(out + written, append_header, header_length);
        written += header_length;
        for (; i < count; ++i) {
            memcpy(out + written, replacements[i].replacement, replacements[i].length);
            written += replacements[i].length;
        }
    }
    *result_size = needed;
    return ECE_VERTEX_OK;
}

EceVertexStatus ece_slot_vertex_edit(const char *slot, size_t size, EceVertexModel model,
                                    unsigned vertex, int x, int y, int z,
                                    char *out, size_t capacity, size_t *result_size) {
    if (vertex >= ECE_VERTEX_IDS || x < -127 || x > 127 || y < -127 || y > 127 || z < -127 || z > 127)
        return ECE_VERTEX_MALFORMED;
    EceVertexOffset updates[ECE_VERTEX_IDS] = {0};
    updates[vertex] = (EceVertexOffset){true, (int8_t)x, (int8_t)y, (int8_t)z};
    return ece_slot_vertices_edit(slot, size, model, updates, out, capacity, result_size);
}

EceVertexStatus ece_slot_vertex_preview(const char *slot, size_t slot_size, EceVertexModel model,
                                       const float *base, size_t components,
                                       float *out, size_t capacity, uint16_t *moved) {
    if (model != ECE_VERTEX_MODEL_MALE && model != ECE_VERTEX_MODEL_FEMALE) return ECE_VERTEX_UNSUPPORTED;
    if (!slot || !slot_size || !base || !out || !moved || components != 3u * (unsigned)model ||
        capacity < components) return ECE_VERTEX_MALFORMED;
    if (slot_size > ECE_VERTEX_SLOT_LIMIT) return ECE_VERTEX_TOO_LARGE;
    size_t bytes = components * sizeof(*out);
    if (overlaps(base, bytes, out, bytes) || overlaps(base, bytes, moved, sizeof *moved) ||
        overlaps(slot, slot_size, out, bytes) || overlaps(slot, slot_size, moved, sizeof *moved) ||
        overlaps(out, bytes, moved, sizeof *moved)) return ECE_VERTEX_MALFORMED;
    EceSlotVertices edits;
    EceVertexStatus status = ece_slot_vertices(slot, slot_size, &edits);
    if (status != ECE_VERTEX_OK) return status;
    return ece_slot_vertices_project(&edits, model, base, components, out, capacity, moved);
}

EceVertexStatus ece_slot_vertices_project(const EceSlotVertices *edits, EceVertexModel model,
                                         const float *base, size_t components,
                                         float *out, size_t capacity, uint16_t *moved) {
    if (model != ECE_VERTEX_MODEL_MALE && model != ECE_VERTEX_MODEL_FEMALE) return ECE_VERTEX_UNSUPPORTED;
    if (!edits || !base || !out || !moved || components != 3u * (unsigned)model ||
        capacity < components) return ECE_VERTEX_MALFORMED;
    size_t bytes = components * sizeof(*out);
    if (overlaps(base, bytes, out, bytes) || overlaps(base, bytes, moved, sizeof *moved) ||
        overlaps(edits, sizeof *edits, out, bytes) || overlaps(edits, sizeof *edits, moved, sizeof *moved) ||
        overlaps(out, bytes, moved, sizeof *moved)) return ECE_VERTEX_MALFORMED;
    if (edits->vertex_num != (unsigned)model) return ECE_VERTEX_MODEL_MISMATCH;
    if (!edits->version_two) return ECE_VERTEX_UNSUPPORTED;
    unsigned limit = model == ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : ECE_VERTEX_IDS;
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        EceVertexOffset edit = edits->offset[i];
        if (edit.present && (i >= limit || edit.x < -127 || edit.y < -127 || edit.z < -127))
            return ECE_VERTEX_MALFORMED;
    }
    for (size_t i = 0; i < components; ++i)
        if (!isfinite(base[i])) return ECE_VERTEX_MALFORMED;
    /* After this point there is no failing operation. Copy first to keep
     * exact original bits on zero or absent offsets, including signed zero. */
    memcpy(out, base, bytes);
    uint16_t changed = 0;
    for (unsigned i = 0; i < limit; ++i) {
        EceVertexOffset edit = edits->offset[i];
        if (!edit.present) continue;
        const int delta[3] = {edit.x, edit.y, edit.z};
        for (unsigned k = 0; k < 3; ++k) {
            if (delta[k]) out[3*i+k] = (float)((double)base[3*i+k] + delta[k] / 100.0);
        }
        if (memcmp(base + 3*i, out + 3*i, 3 * sizeof(*out))) ++changed;
    }
    *moved = changed;
    return ECE_VERTEX_OK;
}
