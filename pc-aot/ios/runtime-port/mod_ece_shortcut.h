/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum SkyrimEceEntry {
    SKYRIM_ECE_ENTRY_NONE, SKYRIM_ECE_ENTRY_JOURNAL, SKYRIM_ECE_ENTRY_REVIEW, SKYRIM_ECE_ENTRY_FACE
};
enum SkyrimEceEntry skyrim_ece_shortcut_entry(void);
bool skyrim_ece_shortcut_press(enum SkyrimEceEntry button);
void skyrim_ece_shortcut_cancel(void);
/* Verified menu event and a snapshot of the known currently open menus. */
void skyrim_ece_shortcut_event(unsigned menu, bool opening, unsigned open);
void skyrim_ece_shortcut_other(uint32_t name, bool opening);
/* Called once per guest input frame. ASCII letter, backtick, Return, Escape or zero. */
unsigned skyrim_ece_shortcut_frame(void);
/* A close/cancel between input frames must release the synthetic key. */
unsigned skyrim_ece_shortcut_held(void);
