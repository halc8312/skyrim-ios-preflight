/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#ifdef SKYRIM_IOS_MOD_HOOKS
/* Match the tag that LE's registry assigns ColorForm in this VM. The
 * NativeFunction descriptor carries this full pointer, never its low byte. */
static uint32_t classic_color_parameter_type(CPU *cpu, uint32_t registry) {
    uint32_t output = gmalloc(4);
    if (!output) return 0;
    M32(output) = 0;
    const uint32_t args[] = {0x85, output};
    int found = (uint8_t)skse_virtual(cpu, registry, 10, 2, args);
    uint32_t type = M32(output), result = 0;
    if (type >= 0x10000 && type <= GUEST_VA_END - 4 && !(type & 3u)) {
        if (found && M32(type) > 1) result = type; /* registry retains its reference */
        skse_member(cpu, 0x505eb0, output, 0, NULL); /* stock VMClassInfo smart-pointer destructor */
    }
    gfree(output);
    return result;
}
#endif
