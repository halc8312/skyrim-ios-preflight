/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_slot_vertices.h"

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

EceVertexStatus ece_slot_vertices(const char *slot, size_t size, EceSlotVertices *out) {
    if (size > ECE_VERTEX_SLOT_LIMIT) return ECE_VERTEX_TOO_LARGE;
    if (!slot || !size || !out || memchr(slot, 0, size)) return ECE_VERTEX_MALFORMED;
    EceSlotVertices v = {0};
    uint8_t positive[VERTEX_ID_BASE / 8] = {0};
    bool header = false, pairs = false, version = false, rows = false;
    bool picker = false, cheek = false;
    const char *end = slot + size;
    if (size >= 3 && !memcmp(slot, "\xef\xbb\xbf", 3)) slot += 3;
    while (slot < end) {
        const char *p = slot, *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        if (e - p > LINE_LIMIT) return ECE_VERTEX_MALFORMED;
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
        bool packed = id == 800 || (negative && (id == 19 || id >= VERTEX_ID_BASE));
        if (!number(p, e, packed, &value)) return ECE_VERTEX_MALFORMED;
        if (packed && !version) return ECE_VERTEX_UNSUPPORTED;

        if (!negative) {
            if (id >= VERTEX_ID_BASE) return ECE_VERTEX_UNSUPPORTED;
            uint8_t bit = (uint8_t)(1u << (id & 7));
            if (positive[id / 8] & bit) return ECE_VERTEX_MALFORMED;
            positive[id / 8] |= bit;
            if (id == 19) cheek = number(p, e, true, &value);
            if (id == 800) {
                if (value >= ECE_VERTEX_IDS) return ECE_VERTEX_MALFORMED;
                picker = true;
                v.picker = (uint16_t)value;
            }
        } else if (id == 19) {
            if (!value || v.cheek_argb) return ECE_VERTEX_MALFORMED;
            v.cheek_argb = value;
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
            ++v.records;
            v.nonzero += !!(x || y || z);
        } else return ECE_VERTEX_UNSUPPORTED;
    }
    if (!pairs || !rows || (v.cheek_argb && !cheek) || picker != !!v.vertex_num ||
        (v.records && !picker)) return ECE_VERTEX_MALFORMED;
    /* The released 996-vertex main model exposes only IDs 0..887. */
    if (v.vertex_num == 996) {
        if (v.picker >= 888) return ECE_VERTEX_MALFORMED;
        for (unsigned i = 888; i < ECE_VERTEX_IDS; ++i)
            if (v.offset[i].present) return ECE_VERTEX_MALFORMED;
    }
    *out = v;
    return ECE_VERTEX_OK;
}
