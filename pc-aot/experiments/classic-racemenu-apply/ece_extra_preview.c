/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_extra_preview.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && sizeof(double) == 8, "ECE TRI and preview precision");

static unsigned char fold(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static bool equal(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && fold((unsigned char)*a) == fold((unsigned char)*b)) { ++a; ++b; }
    return *a == *b;
}

static char *field(char **line, int separator) {
    char *start = *line;
    if (!start) return NULL;
    char *end = strchr(start, separator);
    *line = end ? end + 1 : NULL;
    if (!end) end = start + strlen(start);
    while (start < end && (*start == ' ' || *start == '\t')) ++start;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) --end;
    *end = 0;
    return start;
}

static bool number(const char *s, unsigned *out) {
    if (!s || !*s) return false;
    unsigned n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || (n = 10 * n + (unsigned)(*s - '0')) > 65535) return false;
    }
    *out = n;
    return true;
}

static bool identifier(const char *name, const char *prefix) {
    if (!name || strlen(name) >= ECE_EXTRA_NAME || strncmp(name, prefix, strlen(prefix))) return false;
    name += strlen(prefix);
    if (!*name) return false;
    for (; *name; ++name) {
        unsigned char c = fold((unsigned char)*name);
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

static EceExtraStatus settings(EceExtraBytes ini, unsigned id, EceExtraInfo *out) {
    static const char *const files[ECE_EXTRA_SOURCES] = {
        "Data/Meshes/actors/character/character assets/femaleheadchargen.tri",
        "baseHeadFemale.tri", "CME_HeadFemale.tri", "ECEHeadFemale.tri", "RANs_HeadFemale.tri", "femalehead.tri"
    };
    if (memchr(ini.bytes, 0, ini.length)) return ECE_EXTRA_MALFORMED;
    bool head = false, slider = false;
    EceExtraStatus result = ECE_EXTRA_OK;
    const uint8_t *p = ini.bytes, *end = p + ini.length;
    if (ini.length >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    while (p < end) {
        const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = (size_t)((nl ? nl : end) - p);
        char buf[1025];
        if (n >= sizeof buf) return ECE_EXTRA_LIMIT;
        memcpy(buf, p, n); buf[n] = 0;
        p = nl ? nl + 1 : end;
        char *line = buf;
        while (*line == ' ' || *line == '\t') ++line;
        if (!*line || *line == '#' || *line == ';' || *line == '[') continue;
        if (*line != '-' && *line != '$') {
            if (!equal(field(&line, '='), "Files")) continue;
            char *target = field(&line, ',');
            if (!target || !*target) return ECE_EXTRA_MALFORMED;
            for (char *c = target; *c; ++c) if (*c == '\\') *c = '/';
            if (!equal(target, files[0])) continue;
            if (head) return ECE_EXTRA_AMBIGUOUS;
            head = true;
            for (unsigned i = 1; i < ECE_EXTRA_SOURCES; ++i) {
                const char *name = field(&line, ',');
                if (!name || !*name) return ECE_EXTRA_NO_SOURCE;
                if (!equal(name, files[i])) return ECE_EXTRA_UNSUPPORTED;
            }
            if (line) return ECE_EXTRA_UNSUPPORTED;
            continue;
        }
        char *label = field(&line, ',');
        unsigned key;
        if (!number(field(&line, ','), &key)) return ECE_EXTRA_MALFORMED;
        if (key != id) continue;
        if (slider) return ECE_EXTRA_AMBIGUOUS;
        slider = true;
        char *type = field(&line, ',');
        char *left = field(&line, ',');
        char *right = field(&line, ',');
        if (!equal(type, "200") || line || !identifier(label, "$CME_") ||
            !identifier(left, "CME_") || !identifier(right, "CME_")) {
            result = ECE_EXTRA_UNSUPPORTED;
            continue;
        }
        if (equal(left, right)) return ECE_EXTRA_AMBIGUOUS;
        memcpy(out->label, label, strlen(label) + 1);
        memcpy(out->left, left, strlen(left) + 1);
        memcpy(out->right, right, strlen(right) + 1);
    }
    if (!head) return ECE_EXTRA_NO_SOURCE;
    return slider ? result : ECE_EXTRA_NO_SLIDER;
}

static uint32_t u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int i16(const uint8_t *p) {
    int value = (int)p[0] + 256 * (int)p[1];
    return value < 32768 ? value : value - 65536;
}

static float real(const uint8_t *p) {
    uint32_t bits = u32(p);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

typedef struct {
    const uint8_t *base, *triangles;
    uint32_t vertices, faces, uv;
} Shape;

typedef struct {
    const uint8_t *triples;
    float scale;
    unsigned source, record;
} Side;

static EceExtraStatus scan(EceExtraBytes file, unsigned source, Shape *head, const EceExtraInfo *def, Side side[2]) {
    const uint8_t *b = file.bytes;
    if (file.length < 64) return ECE_EXTRA_MALFORMED;
    if (memcmp(b, "FRTRI003", 8) || u32(b+16) || u32(b+20) || u32(b+24) || u32(b+32) != 1)
        return ECE_EXTRA_UNSUPPORTED;
    for (size_t i = 40; i < 64; i += 4) if (u32(b+i)) return ECE_EXTRA_UNSUPPORTED;
    unsigned n = u32(b+8), faces = u32(b+12), uv = u32(b+28), count = u32(b+36);
    if (!n || !faces || !uv || !count) return ECE_EXTRA_MALFORMED;
    if (n > ECE_EXTRA_VERTICES || faces > 4096 || uv > 4096 || count > ECE_EXTRA_RECORDS) return ECE_EXTRA_LIMIT;
    size_t off = 64 + 12*n + 24*faces + 8*uv;
    if (off > file.length) return ECE_EXTRA_MALFORMED;
    const uint8_t *base = b + 64, *tris = base + 12*n, *tex = tris + 12*faces;
    for (unsigned k = 0; k < 3*n; ++k) if (!isfinite(real(base + k*4))) return ECE_EXTRA_MALFORMED;
    for (unsigned k = 0; k < 2*uv; ++k) if (!isfinite(real(tex + k*4))) return ECE_EXTRA_MALFORMED;
    for (unsigned k = 0; k < 3*faces; ++k)
        if (u32(tris + k*4) >= n || u32(tex + 8*uv + k*4) >= uv) return ECE_EXTRA_MALFORMED;
    if (source == ECE_EXTRA_CHARGEN) *head = (Shape){base, tris, n, faces, uv};
    if (head->vertices != n || head->faces != faces || head->uv != uv ||
        memcmp(head->triangles, tris, faces * 12)) return ECE_EXTRA_MESH;
    /* Unused add-ons can have different base positions or UV layouts.
     * Require the whole geometry block to agree on the two used sources. */
    if ((source == ECE_EXTRA_BASE || source == ECE_EXTRA_CME) && memcmp(head->base, base, off - 64))
        return ECE_EXTRA_MESH;
    for (unsigned i = 0; i < count; ++i) {
        if (file.length - off < 4) return ECE_EXTRA_MALFORMED;
        unsigned len = u32(b + off); off += 4;
        if (len < 2 || len > 256 || file.length - off < len + 4 + 6*n || b[off + len - 1])
            return ECE_EXTRA_MALFORMED;
        for (unsigned j = 0; j + 1 < len; ++j)
            if (b[off+j] < 32 || b[off+j] >= 127) return ECE_EXTRA_MALFORMED;
        const char *name = (const char *)(b + off);
        off += len;
        float scale = real(b + off);
        if (!isfinite(scale) || scale <= 0) return ECE_EXTRA_MALFORMED;
        int which = equal(name, def->left) ? 0 : equal(name, def->right) ? 1 : -1;
        if (which >= 0) {
            if (side[which].triples) return ECE_EXTRA_AMBIGUOUS;
            side[which] = (Side){b + off + 4, scale, source, i};
        }
        off += 4 + 6*n;
    }
    return off == file.length ? ECE_EXTRA_OK : ECE_EXTRA_MALFORMED;
}

static bool overlap(const void *a, size_t na, const void *b, size_t nb) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x < na : x - y < nb;
}

EceExtraStatus ece_extra_head_preview(const EceExtraInput *input, unsigned id, double coefficient,
                                      double *xyz, size_t xyz_count, EceExtraInfo *info) {
    if (!input || !info || !xyz || !isfinite(coefficient) || fabs(coefficient) > 1.0 ||
        id < 44 || id > 65535) return ECE_EXTRA_INVALID;
    if (!input->ini.bytes || !input->ini.length) return ECE_EXTRA_NO_SOURCE;
    if (input->ini.length > ECE_EXTRA_INI_LIMIT) return ECE_EXTRA_LIMIT;
    EceExtraInfo def = {0};
    EceExtraStatus error = settings(input->ini, id, &def);
    if (error) return error;
    Shape head = {0};
    Side sides[2] = {{0}};
    for (unsigned s = 0; s < ECE_EXTRA_SOURCES; ++s) {
        EceExtraBytes file = input->head[s];
        if (!file.bytes || !file.length) return ECE_EXTRA_NO_SOURCE;
        if (file.length > ECE_EXTRA_TRI_LIMIT) return ECE_EXTRA_LIMIT;
        error = scan(file, s, &head, &def, sides);
        if (error) return error;
    }
    if (!sides[0].triples || !sides[1].triples) return ECE_EXTRA_NO_PAIR;
    if (sides[0].source != ECE_EXTRA_CME || sides[1].source != ECE_EXTRA_CME) return ECE_EXTRA_UNSUPPORTED;
    if (xyz_count < 3*head.vertices) return ECE_EXTRA_LIMIT;
    size_t bytes = 3*head.vertices * sizeof *xyz;
    if (overlap(xyz, bytes, info, sizeof *info) || overlap(xyz, bytes, input, sizeof *input) ||
        overlap(info, sizeof *info, input, sizeof *input)) return ECE_EXTRA_INVALID;
    for (unsigned k = 0; k <= ECE_EXTRA_SOURCES; ++k) {
        EceExtraBytes src = k == ECE_EXTRA_SOURCES ? input->ini : input->head[k];
        if (overlap(xyz, bytes, src.bytes, src.length) || overlap(info, sizeof *info, src.bytes, src.length))
            return ECE_EXTRA_INVALID;
    }
    const Side *s = &sides[coefficient < 0 ? 0 : 1];
    const double weight = (double)s->scale * fabs(coefficient);
    double next[3 * ECE_EXTRA_VERTICES];
    for (unsigned i = 0; i < head.vertices; ++i) {
        bool moved = false;
        for (unsigned j = 3*i; j < 3*i+3; ++j) {
            const double src = real(head.base + 4*j);
            const double delta = weight * i16(s->triples + 2*j);
            next[j] = delta ? src + delta : src;
            if (fabs(next[j]) > FLT_MAX) return ECE_EXTRA_MALFORMED;
            moved |= next[j] != src;
        }
        def.moved += moved;
    }
    def.vertices = (uint16_t)head.vertices;
    def.left_record = (uint16_t)sides[0].record;
    def.right_record = (uint16_t)sides[1].record;
    memcpy(xyz, next, bytes);
    *info = def;
    return ECE_EXTRA_OK;
}
