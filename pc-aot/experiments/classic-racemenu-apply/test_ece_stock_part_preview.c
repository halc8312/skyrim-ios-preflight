/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_stock_part_preview.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const unsigned char sentinel = 0xa5;
static float xyz[3*ECE_STOCK_MAX_VERTICES];
static uint16_t indices[3*ECE_STOCK_MAX_TRIANGLES];

static uint8_t *blob(size_t *length) {
    uint32_t len;
    assert(fread(&len, sizeof len, 1, stdin) == 1 && len <= 4*1024*1024);
    uint8_t *buf = malloc(len + 1);
    assert(buf && fread(buf, 1, len, stdin) == len);
    *length = len;
    return buf;
}

static void untouched(const void *value, size_t begin, size_t extent) {
    const unsigned char *bytes = value;
    for (size_t i = begin; i < extent; ++i) assert(bytes[i] == sentinel);
}

int main(int argc, char **argv) {
    assert(argc == 2);
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
    assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    const char *mode = argv[1];
    SkyrimEcePartInfo expected;
    assert(fread(&expected, sizeof expected, 1, stdin) == 1);
    size_t slot_length, ini_length, tri_length;
    uint8_t *slot = blob(&slot_length), *ini = blob(&ini_length), *tri = blob(&tri_length);
    assert(fgetc(stdin) == EOF);
    SkyrimEceStockFace face;
    assert(skyrim_ece_slot_face_preview((const char *)slot, slot_length, &face) == SKYRIM_ECE_SLOT_OK);
    EceStockPartSummary s;
    memset(&s, sentinel, sizeof s);
    memset(xyz, sentinel, sizeof xyz);
    memset(indices, sentinel, sizeof indices);
    size_t capacity = sizeof xyz / sizeof *xyz, corners = sizeof indices / sizeof *indices;
    uint16_t *list = indices;
    if (!strcmp(mode, "nan")) { face.present |= 1u << 17; face.value[17] = NAN; }
    if (!strcmp(mode, "range")) { face.present |= 1u << 17; face.value[17] = 1.01f; }
    if (!strcmp(mode, "mask")) face.present |= 1u << 20;
    if (!strcmp(mode, "short")) capacity = 1;
    if (!strcmp(mode, "short-indices")) corners = 1;
    if (!strcmp(mode, "omit-indices")) { list = NULL; corners = 0; }
    if (!strcmp(mode, "overlap")) list = (uint16_t *)(void *)xyz;
    EceStockPreviewStatus st = ece_stock_part_preview(&expected,
        strcmp(mode, "missing-ini") ? ini : NULL, ini_length, strcmp(mode, "missing-tri") ? tri : NULL,
        tri_length, &face, xyz, capacity, list, corners, &s);
    uint32_t status = (uint32_t)st;
    assert(fwrite(&status, sizeof status, 1, stdout) == 1);
    size_t nf = 0, ni = 0;
    if (st == ECE_STOCK_PREVIEW_OK) {
        uint32_t info[] = {s.vertices, s.triangles, s.moved, s.applied, s.absent, s.deadband, s.missing};
        nf = 3u*s.vertices;
        ni = list ? 3u*s.triangles : 0;
        assert(fwrite(info, sizeof info, 1, stdout) == 1);
        assert(fwrite(xyz, sizeof *xyz, nf, stdout) == nf);
        assert(fwrite(indices, sizeof *indices, ni, stdout) == ni);
    } else untouched(&s, 0, sizeof s);
    untouched(xyz, nf*sizeof *xyz, sizeof xyz);
    untouched(indices, ni*sizeof *indices, sizeof indices);
    free(tri);
    free(ini);
    free(slot);
    return 0;
}
