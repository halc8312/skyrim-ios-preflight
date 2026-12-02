/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "ece_head_geometry.h"

typedef struct {
    uint32_t part, geometry, path, entry, model, payload, linked_tri, positions;
    /* Flag 1 in 5A5B70 routes ordinary records to the FOD extra array.
     * A complete negative lookup leaves extra zero. The caller must reject
     * this case on every shape that will actually receive a morph. */
    uint32_t extra, extra_key, extra_positions, extra_vertices, extra_capacity;
} EceGeometryModel;

typedef struct {
    EceHeadLayout layout;
    /* Indices below layout.count correspond to layout.parts. Remaining
     * models are stock lookups with an empty TRI path. */
    unsigned model_count;
    EceGeometryModel models[ECE_HEAD_PART_LIMIT];
} EceGeometryLease;

/* Only for a synchronous, already-owned FaceGen update on rt_current_cpu()
 * with the same live guest ESP spilled. The caller must keep the stock manager,
 * selected part list, head parts, interned names, scene edges and the
 * membership of each shape's extra array stable.
 * read must probe live mapped memory and must not call back into the game.
 * Supply a zero-initialized lease. Output is borrowed until release.
 * Do not modify, copy or nest a lease. */
bool ece_geometry_acquire(EceGeometryLease *lease, struct CPU *cpu, uint32_t face,
                          uint32_t list, uint32_t count, EceNoseRead read, void *context);

/* Recaptures the original list and model cache membership. The caller must
 * separately verify the selected face/list, TRI sources and write readiness.
 * linked_tri is only an identity to compare with an independently held TRI. */
bool ece_geometry_current(const EceGeometryLease *lease);

/* Recheck, then try all CPU data write locks in ascending address order.
 * No waits, cache lookups or other guest work in the locked section.
 * In particular, do not call 5A4070 or 5A5B70 there. Both look up
 * resources even when cached. current() is unavailable until unlock. */
bool ece_geometry_lock(EceGeometryLease *lease);
bool ece_geometry_unlock(EceGeometryLease *lease);

/* Release even if current() failed. Use the original thread, CPU and live
 * stack. Release unlocks first if necessary. A different owner cannot
 * take over or dispose of a lease. */
bool ece_geometry_release(EceGeometryLease *lease);
