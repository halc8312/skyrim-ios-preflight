/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mod_ece_profile.h"
#include "ece_extra_preview.h"
#include "ece_quest_face.h"

/* A profile is immutable during the game session. Each returned pointer
 * borrows from *storage, which the caller frees after the last consumer. */
bool skyrim_ece_named_part(unsigned group, bool female, SkyrimEcePart part, int data,
                           bool (*digest)(const void *,size_t,uint8_t[32]),
                           EceNamedPair out[ECE_NAMED_COUNT], void **storage);

/* Bit 0 negative, bit 1 positive: this direction moves an assigned part. */
unsigned skyrim_ece_named_sides(unsigned group,bool female,unsigned id);
