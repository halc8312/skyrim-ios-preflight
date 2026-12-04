/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#ifdef SKYRIM_IOS_MOD_HOOKS
/* GetName asks the LE runtime for the TESFullName subobject. Its offset in
 * the containing form is type-specific. The returned string is the name
 * in the active language, as required by the ECE race replay protocol. */
static int classic_skse_form_name(CPU *cpu, uint32_t receiver, uint32_t result) {
    uint32_t form = classic_form_resolve(cpu, receiver, 0);
    const char *name = "";
    if (form >= 0x10000 && !(form & 3) && form <= GUEST_VA_END - 0x14) {
        const uint32_t args[] = {form, 0, 0x123B000, 0x123B0D8, 0};
        const uint32_t full = skse_member(cpu, 0xF51DAE, 0, 5, args);
        if (full >= 0x10000 && !(full & 3) && full <= GUEST_VA_END - 8) {
            uint32_t address = M32(full + 4);
            if (address >= 0x10000 && address < GUEST_VA_END) {
                size_t room = GUEST_VA_END - address;
                const char *s = str(address);
                size_t limit = room < 65536 ? room : 65536;
                if (strnlen(s, limit) < limit) name = s;
            }
        }
    }
    vm_string(cpu, result, name);
    return 1;
}
#endif
