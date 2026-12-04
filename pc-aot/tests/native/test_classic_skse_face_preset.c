/* SPDX-License-Identifier: GPL-3.0-only */
#include "skse_compat.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>
#ifdef SKYRIM_IOS_MOD_HOOKS
enum { GUEST_VA_END = 0x2000000, NPC = 0x13000, MORPHS = 0x14000, RESULT = 0x11000, HANDLE = 12 };
typedef struct { uint32_t npc; } CPU;
static uint32_t memory[GUEST_VA_END / 4];
#define M32(a) memory[(a) / 4]
#define M8(a) (((uint8_t *)memory)[a])
static uint32_t classic_form_resolve(CPU *cpu, uint32_t handle, unsigned type) { assert(type==0x2b); return handle == HANDLE ? cpu->npc : 0; }
#include "classic_skse_face_preset.h"
#endif

int main(void) {
    unsigned count, found = 0;
    const SkseNative *table = skse_native_table(&count);
    for (unsigned i = 0; i < count; ++i) {
        const SkseNative *fn = table + i;
        if (strcmp(fn->class_name, "ActorBase")) continue;
        const int write = !strcmp(fn->name, "SetFacePreset");
        if (!write && strcmp(fn->name, "GetFacePreset")) continue;
        assert(fn->operation == (S_METHOD | (write ? S_FACE_PRESET_SET : S_FACE_PRESET_GET)));
        assert(fn->argc == 1 + write && fn->result == (write ? 0 : 3));
        assert(fn->args[0] == 3 && (!write || fn->args[1] == 3));
        ++found;
    }
#ifdef SKYRIM_IOS_MOD_HOOKS
    assert(found == 2);
    CPU cpu = {NPC};
    M8(NPC + 0x12) = 0x2B;
    M32(NPC + 0x15C) = MORPHS;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t args[] = {33 + i, i};
        assert(skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, args, RESULT));
        assert(skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_GET, args + 1, RESULT));
        assert(M32(RESULT + 4) == 33 + i && M32(MORPHS + 4 * (19 + i)) == 33 + i);
    }
    assert(!M32(MORPHS + 18 * 4) && !M32(MORPHS + 23 * 4));
    uint32_t invalid[] = {999, 4};
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, invalid, RESULT);
    invalid[1] = UINT32_MAX;
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, invalid, RESULT);
    assert(!M32(MORPHS + 23 * 4) && !M32(MORPHS + 18 * 4));
    invalid[1] = 0;
    skse_classic_face_preset(&cpu, 0, S_FACE_PRESET_SET, invalid, RESULT);
    M8(NPC + 0x12) = 0x29;
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, invalid, RESULT);
    assert(M32(MORPHS + 19 * 4) == 33);
    M8(NPC + 0x12) = 0x2B;
    M32(NPC + 0x15C) = 0x1B11128;
    M32(0x1B11128 + 19 * 4) = 17;
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, invalid, RESULT);
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_GET, invalid + 1, RESULT);
    assert(M32(RESULT + 4) == 17);
    M32(NPC + 0x15C) = GUEST_VA_END - 4;
    skse_classic_face_preset(&cpu, HANDLE, S_FACE_PRESET_SET, invalid, RESULT);
#else
    assert(!found);
#endif
    return 0;
}
