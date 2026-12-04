/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "PcGuestEceEdit.h"
#include "ece_head_geometry.h"
#include "racemenu_apply.h"

/* Experimental. Use only in an isolated, disposable trial. The owner
 * must cover the entire synchronous menu update, including the menu,
 * player, stock FaceGen list and overrides, names and scene graph. */
typedef struct {
    SkyrimRaceMenuScope scope;
    uint32_t face, list, count, index, down, up;
} EceNoseTarget;

/* Only a profile/menu owner may publish this selection. 'current' must
 * report a new nonzero generation after recreation even at the same
 * addresses. It runs only outside data locks. read and writable are
 * pure probes. Neither may call guest code, block, allocate or do I/O.
 * Leave writable NULL in a live game. Stock may run in the isolated
 * trial, but partial writes then require discard without raw recovery.
 * Supplying writable attests exact mapped MEM ranges belonging exclusively to
 * this trial and kept writable until unlock. Only the selected NPC and
 * slider DWORDs and active FOD vertex ranges qualify. No renderer data.
 * In that mode the owner must exclude concurrent readers/writers,
 * including saves, throughout finish. Data locks cannot guarantee this. */
typedef struct {
    EceNoseRead read;
    bool (*current)(void *context, EceNoseTarget *out);
    bool (*writable)(void *context, uint32_t address, size_t size);
} EceNoseOwnerOps;

/* Identities only. Recheck against freshly supplied live references
 * before dereferencing anything. Initialize to zero and do not copy. */
typedef struct {
    EceNoseTarget target;
    const struct CPU *owner;
    uint32_t race, sex, morphs, parts[ECE_HEAD_PART_LIMIT];
    uint32_t row, sliders, slider_count;
    uint32_t save_service, change_map, teb, thread_data;
    unsigned fields;
    SkyrimEceCommitField edit[SKYRIM_ECE_COMMIT_FIELDS];
    float minimum[SKYRIM_ECE_COMMIT_FIELDS], maximum[SKYRIM_ECE_COMMIT_FIELDS];
    float previous[SKYRIM_ECE_COMMIT_FIELDS], chosen[SKYRIM_ECE_COMMIT_FIELDS];
    bool pending, recovery, face;
} EceNoseRequest;

typedef enum {
    ECE_EDIT_REFUSED, ECE_EDIT_CANCELLED, ECE_EDIT_UNCHANGED, ECE_EDIT_VERIFIED,
    ECE_EDIT_RESTORED, /* Exact before state verified. No further edits. */
    ECE_EDIT_DISCARD_REQUIRED /* No retry, inverse, save or publication of this trial. */
} EceNoseEditResult;

bool ece_nose_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                           const char *slot, size_t length);
/* Use the same retained owner for a set of signed stock fields in FaceMorphs
 * order. Unknown, ambiguous or missing row mappings refuse the entire edit.
 * The app supplies only fields that are present in the verified preset.
 * The live face trial requires writable to be NULL. */
bool ece_stock_edit_prepare(EceNoseRequest *request, const EceNoseOwnerOps *ops, void *context,
                            const SkyrimEceFaceCommit *face);
/* Both cancel and submit consume the request. Each chosen slider runs at most
 * once. VERIFIED covers the menu, NPC fields and every checked base morph
 * vertex. It does not cover GFx refresh, MarkChanged, rendering or ESS.
 * Call discard if any required follow-through cannot be verified. */
EceNoseEditResult ece_nose_edit_finish(EceNoseRequest *request, bool confirm, struct CPU *cpu,
                                      const EceNoseOwnerOps *ops, void *context);

/* Process-wide, sticky until restart. Affects this edit facility only.
 * The host must keep failed trial data isolated from ordinary saves. */
bool ece_nose_edit_must_discard(void);
EceNoseEditResult ece_nose_edit_discard(void);
