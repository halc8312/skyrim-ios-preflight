/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "ece_head_geometry.h"

/* The source verifier is external. It must authenticate the selected path,
 * backing file, parser/constructor instance and ordinary TRI metadata.
 * generation is nonzero and never reused for a retired entry. */
typedef struct {
    uint64_t generation;
    uint16_t vertices, records;
    uint8_t down_index, up_index;
    /* Explicitly allow a verified accessory with neither name in its file.
     * Set both indices to zero for this case.
     * This never covers the head, one missing name or unverified data. */
    bool without_nose;
} EceTriSource;

typedef struct {
    EceHeadPart part;
    uint32_t entry, tri, down, up; /* Both record addresses zero only for verified absence. */
    EceTriSource source;
} EceTriLease;

typedef struct {
    unsigned count;
    EceTriLease leases[ECE_HEAD_PART_LIMIT];
} EceTriLeaseSet;

typedef struct {
    EceNoseRead read;
    /* On success, transfer one stock-owned reference for this exact path
     * and vertex count. Zero means failure with no outstanding reference. */
    uint32_t (*lookup)(void *context, uint32_t path, uint16_t vertices);
    void (*release)(void *context, uint32_t entry);
    bool (*source)(void *context, const EceHeadPart *part, uint32_t entry, uint32_t tri, EceTriSource *out);
} EceTriLeaseOps;

typedef bool (*EceTriInspect)(void *user, const EceTriLeaseSet *set);

/* Caller holds the selected layout, geometry, interned NoseDown/NoseUp
 * string addresses and owner context stable. inspect runs synchronously
 * with every entry retained, only after a complete recheck. No borrowed
 * pointers survive return. Only ordinary record names and identities
 * are checked, not the delta buffers. True means inspection succeeded, never that
 * stock application is authorized. No application callback is provided. */
bool ece_tri_lease_visit(const EceHeadLayout *layout, uint32_t down_name, uint32_t up_name,
                         const EceTriLeaseOps *ops, void *context, EceTriInspect inspect, void *user);

/* Only the active callback on its owner thread may recheck this exact set.
 * Failure or reentry invalidates the visit. The full set is also rechecked
 * after a successful callback and released in reverse on every exit. */
bool ece_tri_lease_recheck(const EceTriLeaseSet *set);
