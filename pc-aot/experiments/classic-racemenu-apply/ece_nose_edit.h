/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_head_geometry.h"
#include "racemenu_apply.h"

/* PC experiment. The owner must cover an entire synchronous menu update:
 * the selected profile, menu and player, stock FaceGen list (including
 * overrides), interned names and the scene graph. Never infer these
 * identities from the historical diagnostic flag. No live app entry. */
typedef struct {
    SkyrimRaceMenuScope scope;
    uint32_t face, list, count, index, down, up;
} EceNoseTarget;

/* Only a profile/menu owner may publish this selection. 'current' must
 * report a new nonzero generation after recreation even at the same
 * addresses. It is called only outside data locks. read checks mapped
 * ranges and has no side effects. */
typedef struct {
    EceNoseRead read;
    bool (*current)(void *context, EceNoseTarget *out);
} EceNoseOwnerOps;

/* Identities only. Recheck against freshly supplied live references
 * before dereferencing anything. Initialize to zero and do not copy. */
typedef struct {
    EceNoseTarget target;
    const struct CPU *owner;
    uint32_t race, descriptor, morphs, parts[ECE_HEAD_PART_LIMIT];
    uint32_t save_service, change_map, teb, thread_data;
    float minimum, maximum, previous, chosen;
    bool pending;
} EceNoseRequest;

typedef enum {
    ECE_EDIT_REFUSED, ECE_EDIT_CANCELLED, ECE_EDIT_UNCHANGED, ECE_EDIT_VERIFIED,
    ECE_EDIT_UNCONFIRMED, /* Stock ran but its results could not be verified. */
    ECE_EDIT_CLEANUP_FAILED /* Scope blocked. Do not retry the adjustment. */
} EceNoseEditResult;

bool ece_nose_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                           const char *slot, size_t length);
/* Both cancel and submit consume the request. Stock runs at most once.
 * VERIFIED covers the menu, NPC scalar and every checked base morph
 * vertex. It does not cover GFx refresh, MarkChanged, rendering or ESS. */
EceNoseEditResult ece_nose_edit_finish(EceNoseRequest *request, bool confirm, struct CPU *cpu,
                                      const EceNoseOwnerOps *ops, void *context);
