/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
/* Mesh optimisation for Skyrim LE (NIF 20.2.0.7, user version 12, BS version 83).
 *
 * Portable C, no Apple headers. Every change keeps what is drawn identical:
 *  - triangle ORDER (vertex-cache reuse), each triangle keeping its three indices in order;
 *  - vertex ORDER inside skin partitions and static meshes (memory locality);
 *  - an all-white vertex colour array removed together with the shader's "vertex colours" flag
 *    (the same state the game's own colourless meshes are in);
 *  - identical vertices welded, unused vertices and zero-area triangles dropped (static meshes);
 *  - shapes with the same parent, material and transform merged into one (opt-in; fewer draw calls).
 * Block order, block numbers, the header and the footer are preserved; only the sizes in the block
 * table change when a block's size changes.
 *
 * Left alone, on purpose (counted in the statistics):
 *  - shapes drawn with alpha blending (the order of blended triangles is visible), shapes without a
 *    BSLightingShaderProperty, shapes whose data block is shared;
 *  - BSLODTriShape, NiTriStrips and other kinds (only NiTriShape and BSSegmentedTriShape are handled;
 *    a segmented shape is only reordered inside each of its segments);
 *  - vertex renumbering of anything animated, skinned or morphed (and of every file the caller marks
 *    SKYRIM_MESHOPT_NO_VERTEX_CHANGES, such as heads with a .tri file);
 *  - any block that does not parse to exactly its recorded size;
 *  - anything that would not get better. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What may change (OR the bits together). */
#define SKYRIM_MESHOPT_PARTITIONS 1u            /* triangle order in NiSkinPartition (what the engine draws for skinned shapes) */
#define SKYRIM_MESHOPT_SHAPES 2u                /* triangle order in the shape data of unskinned shapes */
#define SKYRIM_MESHOPT_SKINNED_SHAPES 4u        /* triangle order in the shape data of skinned shapes (kept in step) */
#define SKYRIM_MESHOPT_PARTITION_VERTICES 8u    /* vertex order inside skin partitions */
#define SKYRIM_MESHOPT_STATIC_VERTICES 16u      /* vertex order of static shapes */
#define SKYRIM_MESHOPT_WHITE_COLORS 32u         /* drop all-white vertex colours (+ the shader flag) */
#define SKYRIM_MESHOPT_WELD 64u                 /* weld identical vertices, drop unused vertices / zero-area triangles */
#define SKYRIM_MESHOPT_MERGE 128u               /* merge same-material static shapes under one parent (opt-in) */
#define SKYRIM_MESHOPT_NO_VERTEX_CHANGES 256u   /* never renumber vertices of this file (heads with a .tri, etc.) */

typedef struct {
    unsigned shapes;            /* NiTriShape / BSSegmentedTriShape blocks seen */
    unsigned partitions;        /* NiSkinPartition partitions seen */
    unsigned reordered;         /* triangle arrays (or segments) whose order was changed */
    unsigned kept_worse;        /* arrays left as they were because the new order was not better */
    unsigned skipped_blend;     /* shapes left alone because they are drawn with alpha blending */
    unsigned skipped_other;     /* shapes/partitions of a kind that is not handled */
    unsigned unreadable;        /* blocks that did not parse to their recorded size */
    double triangles;           /* triangles looked at (reordered + kept_worse) */
    double acmr_before;         /* sum of ACMR (16-entry FIFO) * triangles before */
    double acmr_after;          /* ... after (equal to before for arrays that were kept) */
    unsigned vertex_reordered;  /* partitions / static shapes whose vertices were renumbered */
    unsigned colors_removed;    /* shapes whose all-white colours were dropped */
    unsigned welded_vertices;   /* vertices removed (identical to another, or unused) */
    unsigned degenerate_removed;/* zero-area triangles removed */
    unsigned merged_shapes;     /* shapes folded into another */
    double vertices_before;     /* vertices of the shapes that were looked at for vertex work */
    double vertices_after;
} SkyrimMeshoptStats;

/* Reorders n triangles (3*n indices, all < nv, n <= 65535, nv <= 65536) in place. Each triangle keeps
 * its three indices in their original order. Deterministic. Returns 0, or a negative number when the
 * input is invalid (the array is then untouched). The result is verified to be a permutation of the
 * input (as ordered triples); if that check ever failed, the input is restored and -2 is returned. */
int skyrim_meshopt_reorder(uint16_t *tris, size_t n, size_t nv);

/* Average cache miss ratio: vertex-shader runs per triangle with a FIFO of `cache` entries
 * (use 16). Lower is better. Indices >= nv count as one extra vertex. */
double skyrim_meshopt_acmr(const uint16_t *tris, size_t n, size_t nv, unsigned cache);

/* Optimises one NIF. On success returns 0 and sets *out to a malloc'ed buffer (free it with
 * skyrim_meshopt_free) of *out_size bytes; the buffer is byte-identical to the input when nothing
 * could be improved. Returns a negative number when the header was not understood (*out is then NULL). */
int skyrim_meshopt_nif_ex(const uint8_t *nif, size_t size, unsigned targets, uint8_t **out, size_t *out_size,
                          SkyrimMeshoptStats *stats);
void skyrim_meshopt_free(void *p);

/* In-place variant for changes that keep the size (everything except WHITE_COLORS, WELD and MERGE).
 * Returns 0, -1 for an unreadable header, or -3 when the requested changes would have changed the
 * size (the buffer is then untouched). */
int skyrim_meshopt_nif(uint8_t *nif, size_t size, unsigned targets, SkyrimMeshoptStats *stats);

typedef struct {
    float rotation[3][3]; /* Row-major NiTransform rotation. */
    float translation[3];
    float scale;
} SkyrimSkeletonPose;

/* Count exact names of reachable classic skeleton nodes. If poses is
 * provided, compose each unique node's file rest pose from the root.
 * A zero scale marks an unavailable pose without changing the hit count.
 * An unknown layout or malformed tree returns 0 and leaves outputs untouched. */
int skyrim_classic_skeleton_poses(const uint8_t *bytes, size_t size, const char *const *names,
                                  unsigned count, unsigned *matches, SkyrimSkeletonPose *poses);
int skyrim_nif_pose_valid(const SkyrimSkeletonPose *pose);

int skyrim_classic_nif_layout(const uint8_t *bytes,size_t size,size_t max_blocks);

#ifdef __cplusplus
}
#endif
