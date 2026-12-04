/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_tri_file.h"
#include <math.h>

_Static_assert(sizeof(float) == 4, "TRI positions and scale are binary32");

EceTriStatus ece_tri_open_source(const uint8_t *b, size_t length, EceTriFile *out) {
    if (!b || !out || length < 64) return ECE_TRI_FORMAT;
    if (length > 4u * 1024u * 1024u) return ECE_TRI_LIMIT;
    if (memcmp(b, "FRTRI003", 8) || ece_tri_u32(b + 16) || ece_tri_u32(b + 20) ||
        ece_tri_u32(b + 24) || ece_tri_u32(b + 32) != 1) return ECE_TRI_UNSUPPORTED;
    for (unsigned i = 40; i < 64; i += 4)
        if (ece_tri_u32(b + i)) return ECE_TRI_UNSUPPORTED;
    unsigned n = ece_tri_u32(b + 8), faces = ece_tri_u32(b + 12);
    unsigned uv = ece_tri_u32(b + 28), count = ece_tri_u32(b + 36);
    if (!n || !faces || !uv) return ECE_TRI_FORMAT;
    if (n > 1024 || faces > 4096 || uv > 4096 || count > 256) return ECE_TRI_LIMIT;
    size_t offset = 64 + 12*n + 24*faces + 8*uv;
    if (offset > length || (!count && offset != length)) return ECE_TRI_FORMAT;
    const uint8_t *base = b + 64, *tris = base + 12*n, *tex = tris + 12*faces;
    for (unsigned i = 0; i < 3*n; ++i)
        if (!isfinite(ece_tri_float(base + 4*i))) return ECE_TRI_FORMAT;
    for (unsigned i = 0; i < 2*uv; ++i)
        if (!isfinite(ece_tri_float(tex + 4*i))) return ECE_TRI_FORMAT;
    for (unsigned i = 0; i < 3*faces; ++i) {
        if (ece_tri_u32(tris + 4*i) >= n || ece_tri_u32(tex + 8*uv + 4*i) >= uv)
            return ECE_TRI_FORMAT;
    }
    *out = (EceTriFile){b, base, tris, length, offset, n, faces, uv, count, 0};
    return ECE_TRI_OK;
}

EceTriStatus ece_tri_open(const uint8_t *b, size_t length, EceTriFile *out) {
    EceTriFile file;
    if (!out) return ECE_TRI_FORMAT;
    EceTriStatus status = ece_tri_open_source(b, length, &file);
    if (status != ECE_TRI_OK) return status;
    if (!file.records) return ECE_TRI_FORMAT;
    *out = file;
    return ECE_TRI_OK;
}

static EceTriStatus next_record(EceTriFile *f, EceTriRecord *out, int empty_source) {
    if (!f || !out || !f->bytes || f->next >= f->records || f->offset > f->length ||
        f->length - f->offset < 4) return ECE_TRI_FORMAT;
    size_t start = f->offset + 4;
    unsigned len = ece_tri_u32(f->bytes + f->offset);
    if (len < 2 || len > 256 || f->length - start < len + 4 + 6*f->vertices)
        return ECE_TRI_FORMAT;
    const uint8_t *name = f->bytes + start;
    if (name[len-1]) return ECE_TRI_FORMAT;
    for (unsigned j = 0; j + 1 < len; ++j)
        if (name[j] < 32 || name[j] >= 127) return ECE_TRI_FORMAT;
    float scale = ece_tri_float(name + len);
    if (!isfinite(scale) || scale < 0.0f) return ECE_TRI_FORMAT;
    if (scale == 0.0f) {
        if (!empty_source) return ECE_TRI_FORMAT;
        const uint8_t *xyz=name+len+4;
        for (size_t i=0;i<6*f->vertices;++i) if (xyz[i]) return ECE_TRI_FORMAT;
    }
    size_t end = start + len + 4 + 6*f->vertices;
    if (f->next + 1 == f->records && end != f->length) return ECE_TRI_FORMAT;
    *out = (EceTriRecord){(const char *)name, scale, name + len + 4};
    f->offset = end;
    ++f->next;
    return ECE_TRI_OK;
}

EceTriStatus ece_tri_next(EceTriFile *f, EceTriRecord *out) {
    return next_record(f,out,0);
}

EceTriStatus ece_tri_next_source(EceTriFile *f, EceTriRecord *out) {
    return next_record(f,out,1);
}
