/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "PcGuestEceEdit.h"
#include "mod_ece_slot.h"
#include <stddef.h>
typedef bool (*SkyrimEceRead)(void *, uint32_t, void *, size_t);
/* At the original retained RaceSexMenu frame only. These do not call the game. */
bool skyrim_ece_menu_ygnord_source(SkyrimEceRead, void *, uint32_t race_id);
bool skyrim_ece_menu_owner(SkyrimEceRead read, void *ctx, uint32_t menu, uint32_t *actor, uint32_t *base);
bool skyrim_ece_menu_descriptors(SkyrimEceRead read, void *ctx, uint32_t menu, SkyrimEceCommit *op);
/* Resolve the stock type and FaceMorphs index for every requested field.
 * Output is preserved if a field is missing, ambiguous or outside its range. */
bool skyrim_ece_menu_face(SkyrimEceRead read, void *ctx, const SkyrimEceCommit *anchor,
                          const SkyrimEceStockFace *face, SkyrimEceFaceCommit *out);
