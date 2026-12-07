/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* f_882290 selects one of two initialized race descriptor arrays. */
static inline uint32_t skyrim_ece_race_rows(bool female) { return female ? 0xccu : 0xc0u; }

/* Base playable races sharing the authenticated LE head/chargen pair for each sex.
 * Keep the ordinary race ID in a generated slot; a mod load index or variant
 * cannot be inferred from the geometry alone. */
static inline const char *skyrim_racemenu_recipient_edid(uint32_t race) {
    switch (race) {
    case 0x13741: return "BretonRace";
    case 0x13742: return "DarkElfRace";
    case 0x13743: return "HighElfRace";
    case 0x13744: return "ImperialRace";
    case 0x13746: return "NordRace";
    case 0x13747: return "OrcRace";
    case 0x13748: return "RedguardRace";
    case 0x13749: return "WoodElfRace";
    default: return 0;
    }
}

static inline bool skyrim_ece_ygnord(uint32_t race) {
    return (race >> 24) && (race >> 24) < 255 &&
           ((race & 0xffffff) == 0x2894 || (race & 0xffffff) == 0x38bb);
}

/* Skyrim.esm LE RACE male and female HEAD references. Only these eight base-game
 * heads share the canonical NIF and authenticated TRI for each sex.
 * Vampire records point to the same head as their corresponding base race.
 * Third-party overrides must still pass the live part, path and TRI checks. */
static inline uint32_t skyrim_ece_race_head(uint32_t race, bool female) {
    /* The optional ECE records are local to the authenticated active ESP.
     * The retained host also verifies its winner and live TESFile index. */
    if (skyrim_ece_ygnord(race)) return (race & 0xff000000u) | (female ? 0x2893u : 0xbf85u);
    switch (race) {
    case 0x13741: case 0x8883c: return female ? 0x51621 : 0x51633; /* Breton */
    case 0x13742: case 0x8883d: return female ? 0x5161c : 0x5162c; /* Dark Elf */
    case 0x13743: case 0x88840: return female ? 0x5161e : 0x5162d; /* High Elf */
    case 0x13744: case 0x88844: return female ? 0x5161d : 0x51630; /* Imperial */
    case 0x13746: case 0x88794: return female ? 0x51623 : 0x5162f; /* Nord */
    case 0x13747: case 0xa82b9: return female ? 0x5161b : 0x5162a; /* Orc */
    case 0x13748: case 0x88846: return female ? 0x51622 : 0x5162e; /* Redguard */
    case 0x13749: case 0x88884: return female ? 0x5161f : 0x5162b; /* Wood Elf */
    default: return 0;
    }
}

/* Presets cannot carry a load-order index. Reserve ff only for comparison
 * of preset metadata, never to select a live object. */
static inline uint32_t skyrim_ece_preset_head(uint32_t race, bool female) {
    if (skyrim_ece_ygnord(race) || race == 0xff002894)
        return 0xff000000u | (female ? 0x2893u : 0xbf85u);
    return skyrim_ece_race_head(race,female);
}
