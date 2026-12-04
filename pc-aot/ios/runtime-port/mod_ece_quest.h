/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "classic_vm_epoch.h"
#include "ece_vertex_record.h"
#include "ece_quest_face.h"

/* Called with the VM commit lock held; the optional predicate must not acquire a lock. */
bool skyrim_ece_quest_accept_if(const SkyrimVmScope *, uint32_t race, unsigned sex,
                                const char *, size_t, bool (*current)(uint64_t), uint64_t serial);
bool skyrim_ece_quest_current(uint32_t race_form_id, unsigned sex, uint64_t *revision, EceVertexRecord *record);
bool skyrim_ece_quest_matches(uint64_t revision);
/* Fast admission only. Authenticate against the current VM before applying. */
uint64_t skyrim_ece_quest_revision_hint(void);
bool skyrim_ece_quest_body_current(uint32_t race, unsigned sex, uint64_t *revision, EceBodySliders *body);
uint64_t skyrim_ece_quest_body_revision_hint(void);
bool skyrim_ece_quest_named_current(uint32_t race,unsigned sex,uint64_t *revision,EceNamedSliders *named);
uint64_t skyrim_ece_quest_named_revision_hint(void);
bool skyrim_ece_quest_accept_wire(const SkyrimVmScope *, uint32_t race, unsigned sex,
                                  const char *wire, size_t length);
void skyrim_ece_quest_cancel_edit(void);
struct CPU;
bool skyrim_ece_quest_edit_hair(struct CPU *, uint32_t rgb);
bool skyrim_ece_quest_edit_body_scaled(struct CPU *, unsigned id, int signed_hundredths);
bool skyrim_ece_quest_edit_body(struct CPU *, unsigned id, int signed_hundredths);
bool skyrim_ece_quest_edit_vertices(struct CPU *, const EceSlotVertices *);
bool skyrim_ece_quest_edit_named_scaled(struct CPU *,unsigned id,int hundredths);
bool skyrim_ece_quest_edit_named(struct CPU *, unsigned id, int hundredths);
bool skyrim_ece_quest_observe(const SkyrimVmScope *, uint32_t race, unsigned sex,
                              const char *wire, size_t length);
void skyrim_ece_quest_pump_replay(struct CPU *);
