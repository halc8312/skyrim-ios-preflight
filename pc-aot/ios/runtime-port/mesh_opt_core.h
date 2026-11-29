/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
/* Mesh triangle reordering for Skyrim LE (NIF 20.2.0.7, user version 12, BS version 83).
 *
 * Portable C, no Apple headers. The only thing it changes is the ORDER of triangles inside the
 * triangle arrays of a NIF: the file size, every other block, every vertex and every triangle
 * (as an ordered index triple, so its winding too) stay exactly as they were. Reordering lets the
 * GPU reuse more of its vertex-shader results, so the picture is the same with less work.
 *
 * What is left alone, on purpose (counted in the statistics):
 *  - shapes drawn with alpha blending, and shapes without a BSLightingShaderProperty
 *    (blended triangles are drawn in array order, so their order is visible);
 *  - shapes whose triangle ranges mean something other than "a list": BSLODTriShape, NiTriStrips,
 *    BSSubIndexTriShape and so on (only NiTriShape and BSSegmentedTriShape are handled; a
 *    segmented shape is reordered inside each of its segments, never across a boundary);
 *  - any shape or partition whose block does not parse to exactly its recorded size;
 *  - any shape whose order would not get better. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What skyrim_meshopt_nif may change (OR the bits together). */
#define SKYRIM_MESHOPT_PARTITIONS 1u       /* NiSkinPartition triangles: what the engine draws for skinned shapes */
#define SKYRIM_MESHOPT_SHAPES 2u           /* NiTriShapeData of shapes without a skin */
#define SKYRIM_MESHOPT_SKINNED_SHAPES 4u   /* NiTriShapeData of skinned shapes (not drawn by the engine; kept in step) */

typedef struct {
    unsigned shapes;            /* NiTriShape / BSSegmentedTriShape blocks seen */
    unsigned partitions;        /* NiSkinPartition partitions seen */
    unsigned reordered;         /* arrays (or segments) whose order was changed */
    unsigned kept_worse;        /* arrays left as they were because the new order was not better */
    unsigned skipped_blend;     /* shapes left alone because they are drawn with alpha blending */
    unsigned skipped_other;     /* shapes/partitions of a kind that is not handled */
    unsigned unreadable;        /* blocks that did not parse to their recorded size */
    double triangles;           /* triangles looked at (reordered + kept_worse) */
    double acmr_before;         /* sum of ACMR (16-entry FIFO) * triangles before */
    double acmr_after;          /* ... after (equal to before for arrays that were kept) */
} SkyrimMeshoptStats;

/* Reorders n triangles (3*n indices, all < nv, n <= 65535, nv <= 65536) in place. Each triangle
 * keeps its three indices in their original order. Deterministic. Returns 0, or a negative number
 * when the input is invalid (the array is then untouched). On success the result is verified to be
 * a permutation of the input (as ordered triples); if that check ever failed, the input is restored
 * and -2 is returned. */
int skyrim_meshopt_reorder(uint16_t *tris, size_t n, size_t nv);

/* Average cache miss ratio: vertex-shader runs per triangle with a FIFO of `cache` entries
 * (use 16). Lower is better. Indices >= nv count as one extra vertex. */
double skyrim_meshopt_acmr(const uint16_t *tris, size_t n, size_t nv, unsigned cache);

/* Reorders the triangle arrays of one NIF held in memory, in place. Returns 0 when the header was
 * understood (the statistics say what happened to each shape), or a negative number when it was not
 * (the buffer is then untouched). `stats` may be NULL. */
int skyrim_meshopt_nif(uint8_t *nif, size_t size, unsigned targets, SkyrimMeshoptStats *stats);

#ifdef __cplusplus
}
#endif
