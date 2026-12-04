/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Borrowed little-endian, ordinary FRTRI003 data. Consume all records
 * successfully before interpreting a missing name as an absent morph. */
typedef enum { ECE_TRI_OK, ECE_TRI_FORMAT, ECE_TRI_UNSUPPORTED, ECE_TRI_LIMIT } EceTriStatus;

typedef struct {
    const uint8_t *bytes, *base, *triangles;
    size_t length, offset;
    unsigned vertices, faces, uv, records, next;
} EceTriFile;

typedef struct { const char *name; float scale; const uint8_t *triples; } EceTriRecord;

EceTriStatus ece_tri_open(const uint8_t *bytes, size_t length, EceTriFile *out);
EceTriStatus ece_tri_next(EceTriFile *file, EceTriRecord *out);
/* A valid extension source may contain only topology and zero morphs. */
EceTriStatus ece_tri_next_source(EceTriFile *file, EceTriRecord *out);
EceTriStatus ece_tri_open_source(const uint8_t *bytes, size_t length, EceTriFile *out);

static inline uint32_t ece_tri_u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline int ece_tri_i16(const uint8_t *p) {
    int value = p[0] + 256 * (int)p[1];
    return value < 32768 ? value : value - 65536;
}
static inline float ece_tri_float(const uint8_t *p) {
    uint32_t bits = ece_tri_u32(p);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}
