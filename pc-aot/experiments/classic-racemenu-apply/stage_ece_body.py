"""Scope the exact local-to-world composer to the stock third-person player update."""
from hashlib import sha256
from stage_slider import function_span


def substitute(data, old, new):
    if data.count(old) != 1:
        raise ValueError("ECE body proportions require the reviewed stock call")
    return data.replace(old, new, 1)


def stage(root, world, prior):
    actor_file, compose_file = "exe_138.c", "exe_37.c"
    original = (root / "gen" / compose_file).read_bytes()
    if sha256(original).hexdigest() != "d0b0da2eb3ae374fd70733a4118065365e5b2c32f2412d3c1b5cec177ad8e090":
        raise ValueError("Wrong local transform unit")
    for name, digest in (
        ("exe_276.c","8aa6fb0986cb60f615cdecf9dd49545f400da8091c5449fbb51c6010caf0b116"),
        ("exe_277.c","8f3e127b6b84e1551c802d4278f7faed2c750233b143a270d98f64aa518918e4")
    ):
        if sha256((root/"gen"/name).read_bytes()).hexdigest()!=digest:
            raise ValueError("Wrong regular or flattened world transform caller")
    compiled = prior.get(compose_file, original)
    start, end = function_span(original, "4EC9C0")
    begin, finish = function_span(compiled, "4EC9C0")
    if original[start:end] != compiled[begin:finish]:
        raise ValueError("Another hook changed the body transform composer")
    # No TLS import or storage of a guest object. Only one synchronous update
    # can provide an active CPU. Unrelated update threads take the stock path.
    extern = b'#include "PcGuestEceEdit.h"\nextern struct CPU *skyrim_ece_body_guest_cpu;\n'
    actor = world[actor_file]
    call = b"    esp -= 4; M32(esp) = 0x75CFE0u; SPILL(); f_734F50(c); RELOAD();"
    actor = substitute(actor, call, b"""    bool ece_body_scope = false;
    if (skyrim_ece_nose_commit_selected && ece_player && ece_player == TL32(0x1B2E8E4u) &&
        !__atomic_load_n(&skyrim_ece_body_guest_cpu, __ATOMIC_ACQUIRE) &&
        skyrim_ece_nose_commit_notify(c, SkyrimEceBodyBegin, ece_player, NULL)) {
        struct CPU *empty = NULL;
        ece_body_scope = __atomic_compare_exchange_n(&skyrim_ece_body_guest_cpu,&empty,c,false,
                                                    __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        if (!ece_body_scope) skyrim_ece_nose_commit_notify(c, SkyrimEceBodyEnd, ece_player, NULL);
    }
""" + call + b"""
    if (ece_body_scope) {
        __atomic_store_n(&skyrim_ece_body_guest_cpu,NULL,__ATOMIC_RELEASE);
        skyrim_ece_nose_commit_notify(c, SkyrimEceBodyEnd, ece_player, NULL);
    }""")
    label = b"L_4EC9C0:\n"
    hook = b"""    ;
    const uint32_t ece_ret=M32(esp);
    if ((ece_ret==0xAB53A2u || ece_ret==0xABDF11u || ece_ret==0xABDF21u) &&
        __atomic_load_n(&skyrim_ece_body_guest_cpu,__ATOMIC_RELAXED) == c) {
        const bool flat=ece_ret!=0xAB53A2u;
        const uint32_t src = M32(esp + 8u), dst = esp + (flat ? 32u : 20u);
        if (M32(esp+4u)==dst && (flat ? src==esi : (src==esi+0x20u || src==dst))) {
        SkyrimEceLocalTransform tr = {0};
        tr.anchor.table=flat ? ebp : 0;
        tr.xyz[0]=MF32(src+0x24u); tr.xyz[1]=MF32(src+0x28u); tr.xyz[2]=MF32(src+0x2cu);
        tr.scale=MF32(src+0x30u);
        if (skyrim_ece_nose_commit_notify(c, SkyrimEceBodyLocal, esi, &tr.anchor)) {
            if (src != dst) for (unsigned i=0;i<0x34u;i+=4u) M32(dst+i)=M32(src+i);
            MF32(dst+0x24u)=tr.xyz[0]; MF32(dst+0x28u)=tr.xyz[1]; MF32(dst+0x2cu)=tr.xyz[2];
            MF32(dst+0x30u)=tr.scale;
            M32(esp+8u)=dst;
        }
        }
    }
"""
    body = substitute(original[start:end], label, label + hook)
    return {actor_file: extern + b'struct CPU *skyrim_ece_body_guest_cpu;\n' + actor,
            compose_file: extern + compiled[:begin] + body + compiled[finish:]}
