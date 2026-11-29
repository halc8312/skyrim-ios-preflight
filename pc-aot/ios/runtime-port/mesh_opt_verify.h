/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
/* Independent check that an optimised NIF draws the same picture as the original.
 *
 * Written separately from mesh_opt_core.c (its own header and block parsers, and a different method:
 * order-independent hashes of the drawn triangles, each corner expanded to every vertex attribute).
 * It proves, for the two NIFs it is given:
 *  - the header is identical except the block-size table (which must match the blocks), the footer is
 *    identical, block types and their order are unchanged;
 *  - every block is byte-identical, except
 *      NiTriShapeData: same header fields; the same set of drawn triangles (ordered corner triples,
 *        zero-area triangles ignored); skinned shapes keep their vertices exactly; a segmented shape keeps
 *        its vertices and its triangles inside their segments;
 *      NiSkinPartition: same fields; the same set of drawn triangles (vertex map + weights + bone indices);
 *      BSLightingShaderProperty: only the "vertex colours" flag cleared, and only when its shape dropped
 *        an all-white colour array;
 *      NiNode / BSFadeNode and shapes, only when SKYRIM_MESHOPT_MERGE was requested, and then the drawn
 *        triangles per (parent, material, transform) must be the same.
 * Returns 0 when all of this holds, otherwise a non-zero code and a short reason (static string). */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int skyrim_meshopt_verify(const uint8_t *orig, size_t orig_size, const uint8_t *opt, size_t opt_size,
                          unsigned targets, const char **why);

#ifdef __cplusplus
}
#endif
