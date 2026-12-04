/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#ifdef SKYRIM_IOS_MOD_HOOKS
/* VMIdentifier::GetHandle takes the engine's identifier lock and returns
 * its 64-bit value in EDX:EAX. A plain host load can tear on the game VM. */
static uint32_t classic_form_resolve(CPU *cpu, uint32_t base, unsigned type) {
    if (base < 0x10000 || (base & 3) || base > GUEST_VA_END-8 || M32(base)<0x10000) return 0;
    uint32_t identifier=M32(base+4), policy=M32(0x1ba7008);
    if (identifier<0x10000 || (identifier&3) || identifier>GUEST_VA_END-0x1c ||
        policy<0x10000 || (policy&3) || policy>GUEST_VA_END-4 || M32(policy)!=0x10eba1c) return 0;
    CPU saved=*cpu;
    cpu->r[1]=identifier;
    uint32_t low=rt_invoke(cpu,0xc307c0,0,NULL), high=cpu->r[2];
    *cpu=saved;
    if (!(low|high)) return 0;
    const uint32_t args[]={type,low,high};
    uint32_t form=skse_virtual(cpu,policy,8,3,args);
    if (form<0x10000 || (form&3) || form>GUEST_VA_END-0x14 || (type && M8(form+0x12)!=type) ||
        M32(base+4)!=identifier || M32(0x1ba7008)!=policy) return 0;
    return form;
}
#endif
