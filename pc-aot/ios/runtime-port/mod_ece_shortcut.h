/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum SkyrimEceEntry {
    SKYRIM_ECE_ENTRY_NONE, SKYRIM_ECE_ENTRY_JOURNAL, SKYRIM_ECE_ENTRY_REVIEW, SKYRIM_ECE_ENTRY_FACE
};
enum SkyrimEceEntry skyrim_ece_shortcut_entry(void);
bool skyrim_ece_shortcut_press(enum SkyrimEceEntry button);
/* One-shot handoff only after this confirmed command actually opened RaceSexMenu. */
bool skyrim_ece_shortcut_take_editor(uint64_t profile_generation);
/* Percent of the stock player reference scale. Commands are constructed
 * internally; a review can only submit the value it displayed. */
void skyrim_ece_shortcut_set_slider_scale(unsigned scale);
unsigned skyrim_ece_shortcut_slider_scale(void);
bool skyrim_ece_shortcut_height(unsigned percent);
unsigned skyrim_ece_shortcut_review_height(void);
bool skyrim_ece_shortcut_confirm_height(unsigned percent);
/* UIKit requests are scoped to the profile/load generation captured when
 * opening the editor. The game thread acknowledges only a durable edit. */
bool skyrim_ece_request_hair_rgb(uint64_t profile_generation, uint32_t rgb);
bool skyrim_ece_next_hair_rgb(uint64_t *profile_generation, uint32_t *rgb);
void skyrim_ece_finish_hair_rgb(uint64_t profile_generation, bool success);
int skyrim_ece_hair_result(void);
void skyrim_ece_shortcut_cancel(void);
/* Verified menu event and a snapshot of the known currently open menus. */
void skyrim_ece_shortcut_event(unsigned menu, bool opening, unsigned open);
void skyrim_ece_shortcut_other(uint32_t name, bool opening);
/* Called once per guest input frame. ASCII command key or zero. */
unsigned skyrim_ece_shortcut_frame(void);
/* A close/cancel between input frames must release the synthetic key. */
unsigned skyrim_ece_shortcut_held(void);
