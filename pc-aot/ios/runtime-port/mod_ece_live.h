/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "PcGuestEceEdit.h"
#include "mod_ece_request.h"
#include <stddef.h>
#include "ece_vertex_record.h"
typedef bool (*SkyrimEceHashBytes)(const void *, size_t, uint8_t [32]);
/* Before starting a guest. Directories are borrowed, then duplicated.
 * No profile is bound before the MOD hook selection succeeds. */
bool skyrim_ece_live_configure(const uint8_t profile[16], int profile_fd, int data_fd, SkyrimEceHashBytes);
bool skyrim_ece_live_enable(void);
void skyrim_ece_live_retire(void *unused, uint64_t previous);
bool skyrim_ece_live_notify(struct CPU *, enum SkyrimEceCommitEvent, uint32_t menu, SkyrimEceCommit *);

/* Only the engine callback owning a single player-head construction or
 * confirmed menu visit may call. It guarantees the face and membership
 * stay live and supplies a fresh generation check. A rebuilt head accepts
 * the complete offset once. A reused head requires the caller to supply a
 * verified incremental edit. This function does not record or infer saves. */
typedef struct {
    uint32_t actor, base, face;
    void *context;
    bool (*current)(struct CPU *, const void *);
    PcGuestVertexApply apply;
    bool (*claim_fod)(void *, uint32_t shape, uint32_t model, uint32_t extra, uint32_t positions);
} SkyrimEceVertexLifetime;
typedef enum {
    SKYRIM_ECE_VERTEX_REJECTED, SKYRIM_ECE_VERTEX_VERIFIED,
    SKYRIM_ECE_VERTEX_UNCERTAIN, SKYRIM_ECE_VERTEX_CLEANUP_ERROR
} SkyrimEceVertexResult;
SkyrimEceVertexResult skyrim_ece_live_apply_fresh_vertices(struct CPU *, const SkyrimEceVertexLifetime *,
                                                           const EceVertexRecord *);
