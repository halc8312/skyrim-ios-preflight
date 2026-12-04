/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#ifdef SKYRIM_IOS_MOD_HOOKS
/* TESNPC::FaceMorphs has 19 floats followed by four uint32 presets in LE
 * 1.9.32. Resolve the VM receiver for every invocation. Actor bases without
 * a private morph block can read default presets but cannot modify them. */
static int skse_classic_face_preset(CPU *cpu, uint32_t base, unsigned op,
                                    const uint32_t *args, uint32_t result) {
    const int write = op == S_FACE_PRESET_SET;
    const uint32_t index = args[write ? 1 : 0];
    if (index >= 4) return 1;
    const uint32_t npc = classic_form_resolve(cpu, base, 0x2b);
    if (npc < 0x10000 || npc > GUEST_VA_END - 0x160 || (npc & 3) || M8(npc + 0x12) != 0x2B) return 1;
    const uint32_t morphs = M32(npc + 0x15C);
    if (morphs < 0x10000 || morphs > GUEST_VA_END - 23 * 4 || (morphs & 3)) return 1;
    const uint32_t address = morphs + 4 * (19 + index);
    if (write) {
        if (morphs != 0x1B11128) M32(address) = args[0];
    } else {
        M32(result + 4) = M32(address);
    }
    return 1;
}
#endif
