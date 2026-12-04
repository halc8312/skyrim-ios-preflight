/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#ifdef SKYRIM_IOS_MOD_HOOKS
#include "classic_mod_layout.h"
#include <stdbool.h>
#include <stdatomic.h>

static atomic_bool classic_hair_refresh_pending;

static int classic_color_address(uint32_t address, uint32_t bytes) {
    return address >= 0x10000 && !(address & 3u) && address <= GUEST_VA_END - bytes;
}

/* Read the VMIdentifier handle under LE's own lock, then resolve it through
 * the typed policy. Static ColorForms have ordinary form handles. */
static uint32_t classic_static_receiver(CPU *cpu, uint32_t base, uint32_t expected_type) {
    if (!classic_color_address(base, 8) || M32(base) < 0x10000) return 0;
    uint32_t identifier = M32(base + 4), policy = M32(0x1ba7008);
    if (!classic_color_address(identifier, 0x1c) || !classic_color_address(policy, 4) ||
        M32(policy) != 0x10eba1c) return 0;
    const CPU saved = *cpu;
    cpu->r[1] = identifier;
    const uint32_t id = rt_invoke(cpu, 0xc307c0, 0, NULL), high = cpu->r[2];
    *cpu = saved;
    if (!id || id >> 24 == 0xff || high != 0xffff) return 0;
    const uint32_t args[] = {expected_type, id, high};
    uint32_t form = skse_virtual(cpu, policy, 8, 3, args);
    if (!classic_color_address(form, 0x20) || M8(form + 0x12) != expected_type ||
        M32(form + 0x0c) != id || skse_member(cpu, 0x451a30, 0, 1, &id) != form ||
        M32(base + 4) != identifier || M32(0x1ba7008) != policy) return 0;
    return form;
}

/* ECE 1.59's quest uses its own CLFM 008EA9. Other ColorForms include
 * shared vanilla hair palettes, which must not be changed for every NPC. */
static int classic_ece_owns_hair_color(uint32_t form) {
    static const char owner[] = "CharacterMakingExtender.esp";
    uint32_t id = M32(form + 0x0c), index = id >> 24;
    if ((id & 0xffffff) != 0x008ea9 || index == 0xff) return 0;
    uint32_t handler = M32(CLASSIC_DATA_HANDLER);
    if (!classic_color_address(handler, CLASSIC_LOADED_MODS + 255 * 4)) return 0;
    uint32_t count = M32(handler + CLASSIC_LOADED_COUNT);
    if (count > 255 || index >= count) return 0;
    uint32_t file = M32(handler + CLASSIC_LOADED_MODS + 4 * index);
    return classic_color_address(file, CLASSIC_FILE_INDEX + 1) &&
           M8(file + CLASSIC_FILE_INDEX) == index &&
           !strncasecmp(str(file + CLASSIC_FILE_NAME), owner, sizeof owner);
}

static uint32_t classic_player_head(CPU *cpu, uint32_t *actor) {
    const uint32_t player_id = 0x14, base_id = 7;
    uint32_t player = M32(0x1b2e8e4);
    if (!classic_color_address(player, 0x28) || M8(player + 0x12) != 0x3e ||
        skse_member(cpu, 0x451a30, 0, 1, &player_id) != player) return 0;
    uint32_t npc = M32(player + 0x24);
    if (!classic_color_address(npc, 0x114) || M8(npc + 0x12) != 0x2b ||
        skse_member(cpu, 0x451a30, 0, 1, &base_id) != npc) return 0;
    uint32_t head = M32(npc + 0x110);
    if (!classic_color_address(head, 8)) return 0;
    *actor = player;
    return head;
}

static void classic_write_hair_rgb(uint32_t color, uint32_t rgb) {
    uint32_t abgr = M32(color + 0x1c);
    M32(color + 0x1c) = (abgr & 0xff000000) | ((rgb & 255u) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 255u);
}

/* Resolve the form from the current active load order. Existing non-ECE
 * palettes cannot be used as a destination, even if they have the same RGB. */
bool skse_ece_player_color(CPU *cpu, uint32_t rgb, bool write) {
    uint32_t actor = 0, head = classic_player_head(cpu, &actor);
    uint32_t handler = M32(CLASSIC_DATA_HANDLER);
    if (!head || rgb > 0xffffff || !classic_color_address(handler, CLASSIC_LOADED_MODS + 255 * 4)) return false;
    uint32_t count = M32(handler + CLASSIC_LOADED_COUNT);
    if (count > 255) return false;
    static const char owner[] = "CharacterMakingExtender.esp";
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t file = M32(handler + CLASSIC_LOADED_MODS + i * 4);
        if (!classic_color_address(file, CLASSIC_FILE_INDEX + 1) ||
            strncasecmp(str(file + CLASSIC_FILE_NAME), owner, sizeof owner)) continue;
        uint32_t id = (i << 24) | 0x008ea9;
        uint32_t color = skse_member(cpu, 0x451a30, 0, 1, &id);
        if (!classic_color_address(color, 0x20) || M8(color + 0x12) != 0x85 ||
            M32(color + 0xc) != id || !classic_ece_owns_hair_color(color)) return false;
        if (write) {
            classic_write_hair_rgb(color, rgb);
            M32(head) = color;
            atomic_store_explicit(&classic_hair_refresh_pending, true, memory_order_release);
        }
        return true;
    }
    return false;
}

static int skse_classic_color_form(CPU *cpu, uint32_t base, unsigned op, const uint32_t *args, uint32_t result) {
    if (op == S_PLAYER_HAIR_UPDATE) {
        atomic_store_explicit(&classic_hair_refresh_pending, true, memory_order_release);
        return 1;
    }
    if (op == S_PLAYER_HAIR_COLOR_SET) {
        const uint32_t npc = classic_static_receiver(cpu, base, 0x2b);
        if (!classic_color_address(npc, 0x114) || M32(npc + 0xc) != 7) return 0;
        const uint32_t hair = classic_static_receiver(cpu, args[0], 0x85);
        if (!hair || !classic_ece_owns_hair_color(hair)) return 0;
        const uint32_t head = M32(npc + 0x110);
        if (!classic_color_address(head, 8)) return 0;
        M32(head) = hair; /* TESNPC::HeadData::hairColor; headTexture lives at +4 */
        return 1;
    }
    uint32_t form = classic_static_receiver(cpu, base, 0x85);
    if (!form) return 0;
    uint32_t abgr = M32(form + 0x1c);
    if (op == S_COLOR_FORM_GET) {
        M32(result + 4) = (abgr & 0xff00ff00) | ((abgr & 255u) << 16) | ((abgr >> 16) & 255u);
        return 1;
    }
    if (op != S_COLOR_FORM_SET || !classic_ece_owns_hair_color(form)) return 0;
    classic_write_hair_rgb(form, args[0]);
    return 1;
}

/* Called only after the stock LE task queue drains. Re-resolve the current
 * player and color: a queued request owns no guest object or old save RGB. */
bool skse_ece_refresh_player_hair(CPU *cpu) {
    if (!atomic_load_explicit(&classic_hair_refresh_pending, memory_order_acquire) ||
        !atomic_exchange_explicit(&classic_hair_refresh_pending, false, memory_order_acq_rel)) return false;
    uint32_t player = 0;
    uint32_t head = classic_player_head(cpu, &player);
    if (!head) return false;
    const uint32_t color = M32(head);
    if (!classic_color_address(color, 0x20) || M8(color + 0x12) != 0x85 ||
        !classic_ece_owns_hair_color(color)) return false;
    const uint32_t id = M32(color + 0xc), third_person = 0;
    if (skse_member(cpu, 0x451a30, 0, 1, &id) != color) return false;
    const uint32_t model = skse_virtual(cpu, player, 0x6f, 1, &third_person);
    if (!classic_color_address(model, 4) || M32(0x1b2e8e4) != player || M32(head) != color) return false;
    const uint32_t scratch = gmalloc(20);
    if (!scratch) return false;
    M32(scratch) = scratch + 4;
    for (unsigned i = 0; i < 3; ++i) MF32(scratch + 4 + 4 * i) = M8(color + 0x1c + i) / 128.0f;
    MF32(scratch + 16) = 1.0f;
    const uint32_t tint[] = {model, scratch};
    skse_member(cpu, 0x5a9890, 0, 2, tint);
    gfree(scratch);
    return true;
}
#endif
