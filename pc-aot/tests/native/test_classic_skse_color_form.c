/* SPDX-License-Identifier: GPL-3.0-only */
#include "skse_compat.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#ifdef SKYRIM_IOS_MOD_HOOKS
#include "classic_mod_layout.h"
enum { GUEST_VA_END = 0x2000000, BASE = 0x10100, HANDLE = 0x10200, POLICY = 0x10300,
       COLOR = 0x10400, RESULT = 0x10500, NPC_BASE = 0x10600, NPC = 0x10700,
       NPC_HANDLE = 0x10900, HEAD = 0x10a00, SCRATCH = 0x10b00, TYPE = 0x10c00,
       REGISTRY = 0x10d00, PLAYER = 0x10e00, MODEL = 0x10f00, HANDLER = 0x20000, FILE2 = 0x24000 };
typedef struct { uint32_t r[8]; } CPU;
static uint32_t words[GUEST_VA_END / 4], handle_id = 0x02008ea9, handle_high = 0xffff, canonical = COLOR;
static uint32_t actor_id = 7;
static unsigned allocations, releases, lookup_succeeds = 1;
static unsigned tints;
static uint32_t root_model = MODEL;
#define M32(a) words[(a) / 4]
#define M8(a) (((uint8_t *)words)[a])
typedef float __attribute__((may_alias)) guest_float;
#define MF32(a) (*(guest_float *)&M32(a))
static const char *str(uint32_t address) { return (char *)&M8(address); }
static uint32_t gmalloc(unsigned size) {
    assert((size == 4 || size == 20) && !allocations);
    ++allocations;
    return SCRATCH;
}
static void gfree(uint32_t ptr) { assert(ptr == SCRATCH && allocations == 1); --allocations; }
static uint32_t rt_invoke(CPU *cpu, uint32_t pc, unsigned count, const uint32_t *args) {
    assert((cpu->r[1] == HANDLE || cpu->r[1] == NPC_HANDLE) && pc == 0xc307c0 && !count && !args);
    cpu->r[2] = handle_high;
    return cpu->r[1] == HANDLE ? handle_id : actor_id;
}
static uint32_t skse_virtual(CPU *cpu, uint32_t policy, unsigned slot, unsigned count, const uint32_t *args) {
    if (slot == 0x6f) {
        assert(policy == PLAYER && count == 1 && args[0] == 0);
        return root_model;
    }
    if (slot == 10) {
        assert(policy == REGISTRY && count == 2 && args[0] == 0x85 && args[1] == SCRATCH);
        if (lookup_succeeds) { M32(SCRATCH) = TYPE; ++M32(TYPE); }
        return lookup_succeeds;
    }
    assert(policy == POLICY && slot == 8 && count == 3 && cpu->r[1] == 7 && cpu->r[2] == 9);
    if (args[0] == 0x2b) { assert(args[1] == actor_id && args[2] == 0xffff); return NPC; }
    assert(args[0] == 0x85 && args[1] == handle_id && args[2] == handle_high);
    return COLOR;
}
static uint32_t skse_member(CPU *cpu, uint32_t pc, uint32_t self, unsigned count, const uint32_t *args) {
    if (pc == 0x5a9890) {
        assert(!self && count == 2 && args[0] == MODEL && args[1] == SCRATCH && M32(SCRATCH) == SCRATCH + 4);
        assert(MF32(SCRATCH + 4) == 0xaa / 128.f && MF32(SCRATCH + 8) == 0xbb / 128.f);
        assert(MF32(SCRATCH + 12) == 0xcc / 128.f && MF32(SCRATCH + 16) == 1.f);
        ++tints;
        return 0;
    }
    if (pc == 0x505eb0) {
        assert(self == SCRATCH && !count && !args && M32(SCRATCH) == TYPE && M32(TYPE));
        --M32(TYPE); ++releases;
        return 0;
    }
    assert(cpu && pc == 0x451a30 && !self && count == 1);
    if (args[0] == actor_id) return NPC;
    if (args[0] == 0x14) return PLAYER;
    assert(args[0] == handle_id);
    return canonical;
}
#include "classic_skse_color_form.h"
#include "classic_skse_color_parameter.h"

static void test_color(void) {
    CPU cpu = {.r = {[1] = 7, [2] = 9}};
    M32(TYPE) = 2;
    assert(classic_color_parameter_type(&cpu, REGISTRY) == TYPE && M32(TYPE) == 2 && !allocations && releases == 1);
    lookup_succeeds = 0;
    assert(!classic_color_parameter_type(&cpu, REGISTRY) && !allocations && releases == 1);
    lookup_succeeds = 1; M32(TYPE) = 0;
    assert(!classic_color_parameter_type(&cpu, REGISTRY) && !M32(TYPE) && !allocations && releases == 2);
    M32(BASE) = 0x11000;
    M32(BASE + 4) = HANDLE;
    M32(0x1ba7008) = POLICY;
    M32(POLICY) = 0x10eba1c;
    M8(COLOR + 0x12) = 0x85;
    M32(COLOR + 0x0c) = handle_id;
    M32(CLASSIC_DATA_HANDLER) = HANDLER;
    M32(HANDLER + CLASSIC_LOADED_COUNT) = 3;
    M32(HANDLER + CLASSIC_LOADED_MODS + 8) = FILE2;
    M8(FILE2 + CLASSIC_FILE_INDEX) = 2;
    memcpy(&M8(FILE2 + CLASSIC_FILE_NAME), "CHARACTERMAKINGEXTENDER.ESP", sizeof "CHARACTERMAKINGEXTENDER.ESP");
    M32(COLOR + 0x1c) = 0x74112233;
    uint32_t input = 0xffaabbcc;
    assert(skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_GET, NULL, RESULT));
    assert(M32(RESULT + 4) == 0x74332211);
    assert(skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    assert(M32(COLOR + 0x1c) == 0x74ccbbaa);
    assert(skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_GET, NULL, RESULT));
    assert(M32(RESULT + 4) == 0x74aabbcc);

    M32(NPC_BASE) = 0x12000; M32(NPC_BASE + 4) = NPC_HANDLE;
    M32(NPC + 0xc) = actor_id;
    M8(NPC + 0x12) = 0x2b;
    M32(NPC + 0x110) = HEAD;
    M32(HEAD + 4) = 0xfeedbabe;
    uint32_t color_value = BASE;
    assert(skse_classic_color_form(&cpu, NPC_BASE, S_PLAYER_HAIR_COLOR_SET, &color_value, RESULT));
    assert(M32(HEAD) == COLOR && M32(HEAD + 4) == 0xfeedbabe);
    M32(0x1b2e8e4) = PLAYER; M8(PLAYER + 0x12) = 0x3e; M32(PLAYER + 0x24) = NPC;
    uint32_t original_color = M32(COLOR + 0x1c);
    assert(skse_ece_player_color(&cpu, 0, false) && M32(COLOR + 0x1c) == original_color);
    assert(!skse_ece_player_color(&cpu, 0x1000000, true));
    assert(!skse_ece_refresh_player_hair(&cpu) && !tints);
    assert(skse_classic_color_form(&cpu, 0, S_PLAYER_HAIR_UPDATE, NULL, RESULT));
    assert(skse_classic_color_form(&cpu, 0, S_PLAYER_HAIR_UPDATE, NULL, RESULT) && !tints);
    assert(skse_ece_refresh_player_hair(&cpu) && tints == 1 && !allocations);
    assert(!skse_ece_refresh_player_hair(&cpu) && tints == 1);
    skse_classic_color_form(&cpu, 0, S_PLAYER_HAIR_UPDATE, NULL, RESULT);
    M32(HEAD) = 0;  /* save transition between request and the task drain */
    assert(!skse_ece_refresh_player_hair(&cpu) && tints == 1);
    M32(HEAD) = COLOR; root_model = 0;
    skse_classic_color_form(&cpu, 0, S_PLAYER_HAIR_UPDATE, NULL, RESULT);
    assert(!skse_ece_refresh_player_hair(&cpu) && tints == 1);
    root_model = MODEL;
    M32(HEAD) = 0; actor_id = 8; M32(NPC + 0xc) = actor_id;
    assert(!skse_classic_color_form(&cpu, NPC_BASE, S_PLAYER_HAIR_COLOR_SET, &color_value, RESULT));
    assert(!M32(HEAD));
    actor_id = 7; M32(NPC + 0xc) = actor_id; M32(NPC + 0x110) = 0;
    assert(!skse_classic_color_form(&cpu, NPC_BASE, S_PLAYER_HAIR_COLOR_SET, &color_value, RESULT));
    M32(NPC + 0x110) = HEAD;

    input = 0;
    ++handle_id; M32(COLOR + 0x0c) = handle_id;
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    --handle_id; M32(COLOR + 0x0c) = handle_id;
    M32(HANDLER + CLASSIC_LOADED_COUNT) = 2;
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    M32(HANDLER + CLASSIC_LOADED_COUNT) = 3;
    M8(FILE2 + CLASSIC_FILE_NAME + sizeof "CharacterMakingExtender.esp" - 1) = 'x';
    assert(!skse_ece_player_color(&cpu, 0, true));
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    assert(!skse_classic_color_form(&cpu, NPC_BASE, S_PLAYER_HAIR_COLOR_SET, &color_value, RESULT) && !M32(HEAD));
    M8(FILE2 + CLASSIC_FILE_NAME + sizeof "CharacterMakingExtender.esp" - 1) = 0;
    canonical = COLOR + 32;
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    canonical = COLOR; handle_high = 0x103e;
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    handle_high = 0xffff; M8(COLOR + 0x12) = 0x2b;
    assert(!skse_classic_color_form(&cpu, BASE, S_COLOR_FORM_SET, &input, RESULT));
    assert(M32(COLOR + 0x1c) == 0x74ccbbaa);
    M8(COLOR + 0x12) = 0x85;
    assert(skse_ece_player_color(&cpu,0xaabbcc,true) && M32(HEAD)==COLOR && M32(HEAD+4)==0xfeedbabe);
    assert(skse_ece_refresh_player_hair(&cpu) && tints==2 && !allocations);
}
#endif

int main(void) {
    unsigned count, found = 0, found_set_hair = 0, found_update = 0;
    const SkseNative *table = skse_native_table(&count);
    for (unsigned i = 0; i < count; ++i) {
        const SkseNative *fn = &table[i];
        if (!strcmp(fn->class_name,"Game") && !strcmp(fn->name,"UpdateHairColor")) {
            assert(!fn->argc && !fn->result && fn->operation == S_PLAYER_HAIR_UPDATE);
            ++found_update;
        }
        if (!strcmp(fn->class_name,"ActorBase") && !strcmp(fn->name,"SetHairColor")) {
            assert(fn->argc == 1 && !fn->result && fn->operation == (S_METHOD | S_PLAYER_HAIR_COLOR_SET));
            ++found_set_hair;
        }
        if (strcmp(fn->class_name, "ColorForm")) continue;
        int write = !strcmp(fn->name, "SetColor");
        assert(write || !strcmp(fn->name, "GetColor"));
        assert(fn->operation == (S_METHOD | (write ? S_COLOR_FORM_SET : S_COLOR_FORM_GET)));
        assert(fn->argc == write && fn->result == (write ? 0 : 3) && (!write || fn->args[0] == 3));
        ++found;
    }
#ifdef SKYRIM_IOS_MOD_HOOKS
    assert(found == 2 && found_set_hair == 1 && found_update == 1);
    test_color();
#else
    assert(!found && !found_set_hair && !found_update);
#endif
    return 0;
}
