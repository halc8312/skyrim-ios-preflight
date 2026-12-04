# SPDX-License-Identifier: GPL-3.0-only
"""Prepare an opt-in ECE edit only on a retained, idle RaceSexMenu tick."""
import hashlib
from pathlib import Path

from stage_ece_nose_witness import call, insert
from stage_ece_task_queue import stage as stage_task_queue
from stage_ece_body import stage as stage_body
from stage_ece_vertex_visit import bodies as vertex_visitor, stage_world
from stage_slider import MARK, SLIDER_SHA256, UPDATE_SHA256, function_span

ORIGINAL = {
    "exe_185.c": SLIDER_SHA256, "exe_186.c": UPDATE_SHA256,
    "exe_262.c": "d9a1ccfb8825564cd5d3be6e41cf70d96fcf24678cb16b9b1c096688517a959c",
}
# ECE witness alone or combined with the earlier chargen_slider/precache.
# The dispatch unit may also carry loading_menu_observe and inventory_fit.
BASES = {
    "exe_185.c": ("5b8a1d5f74f019aa683e6741aa2f45e14d3dd77da30dd4f33f90e32afde290ec",
                  "0e7e937a49fe94b204d66ba93c3bcf51977fc2b02f011bfac19e8a0b61384dd0"),
    "exe_186.c": ("7c50f459fdb2695612e1c4f21b8d34195bcb8f57efc17e75ad6d33ef337e5610",
                  "dbc0d5dd17324f205994d22e4d99023ca35d951a462f97452ff5fd2b2e6dd99f"),
    "exe_262.c": (ORIGINAL["exe_262.c"],
                  "d7451d9415cb30f963cc4fb288a604c3410df270efbc570a77eece23903540ff",
                  "9ad3e819b311fd5c86f09c5ce065a9f1d90ca91bbf95511d9397c168266c3496",
                  "013bcb712498ff9b9eed56fcc82cd41165cf61edb469e97816b5df7bf05aa353"),
}

DECLARATION = b"""#include "PcGuestEceEdit.h"
void skyrim_ece_commit_reset(struct CPU *c, uint32_t menu);
"""
HELPER = Path(__file__).with_name("ece_nose_commit_guest.h")
PRELUDE = b'#include "lift_prelude.h"\n'
ACTOR_SHA256 = "a4f27e15a9ed6604c6f0f1ad54d56f0e62f20f6ccf85f225745df0312b125526"


def body(unit, address):
    start, end = function_span(unit, address)
    return unit[start:end]


def position(data, marker):
    if data.count(marker) != 1:
        raise ValueError("Missing or ambiguous Classic menu site")
    return data.index(marker)


def publish(stock):
    # Use the stock allocator, eight GFx values per descriptor, movie
    # invocation, and matching destruction. Omit race/sex initialization,
    # ALL slider setters, the face rebuild and its unrelated destructors.
    part = body(stock, "882290")
    def after(marker):
        return position(part, marker) + len(marker)
    head = part[:after(call("8822A5", "844210"))]
    rows = part[position(part, b"L_8850BB:\n"):position(part, b"L_885549:\n")]
    tail = part[position(part, b"L_885742:\n"):after(b"L_885753:\n")]
    show = part[position(part, b"L_8857F6:\n"):after(
        call("885809", "A63C40") + b"    esp = (uint32_t)(add32(esp, (uint32_t)0xCu, &f));\n")]
    cleanup = part[after(call("885828", "A49B50")):position(part, b"L_dispatch:\n")]
    head = head.replace(b"void f_882290(CPU *c) {",
                        b"static bool ece_publish(CPU *c, EceDispatch *d) {\n    bool accepted = false;")
    rows = insert(rows, b"L_8850F0:\n", after=b"""    if (ece_interrupted() || edi >= d->op.count ||
        M32(esp + 0x24u) != d->op.count) goto ece_cleanup;
""")
    cleanup = cleanup.replace(b"SPILL(); return;\n", b"SPILL(); return accepted;\n")
    return (head + b"    ebx = 0;\n    goto L_8850BB;\n" + rows + b"L_885549:\n" + tail
            + b"    if (!ece_packet(d, esp + 0x30u)) goto ece_cleanup;\n" + show
            + b"    accepted = eax != 0;\nece_cleanup:\n" + cleanup + b"}\n")


def refresh(unit):
    if hashlib.sha256(unit).hexdigest() != ACTOR_SHA256:
        raise ValueError("Expected the original Classic actor update")
    # A missing actor scene skips both refresh paths. 730EE0 has no bool
    # return. A returned early no-op must never be taken for a refresh.
    part = body(unit, "730EE0").replace(b"void f_730EE0(CPU *c) {",
        b"static bool ece_refresh(CPU *c, EceDispatch *d) {\n    bool issued = false;")
    for site, fn in (("730FC4", "6A3B30"), ("730FE1", "7031A0")):
        part = insert(part, call(site, fn), before=b"""    if (!ecx || !ece_same(d) || M32(esp) != d->op.actor) return false;
""", after=b"    issued = true;\n")
    return part.replace(b"SPILL(); return;\n", b"SPILL(); return issued;\n")


def finish(stock):
    # Keep the full stock protocol and cleanup. Only capture success here,
    # never from another caller, a stale observation, or the refresh alone.
    part = body(stock, "87EDF0").replace(b"void f_87EDF0(CPU *c) {",
        b"static bool ece_finish(CPU *c, EceDispatch *d) {\n    bool accepted = false;")
    part = insert(part, MARK, before=b"""    if (!ece_same(d) || ecx != d->op.base || edx != 0x10A5964u ||
        eax != 0x55B970u || M32(esp) != 0x800u) return false;
""", after=b"    accepted = (uint8_t)eax != 0;\n")
    part = insert(part, call("87EE1A", "730EE0"), before=b"""    if (!ece_same(d) || ecx != d->op.actor || M32(esp) != 1u) return false;
""")
    part = part.replace(b"f_730EE0(c); RELOAD();",
        b"bool refreshed = ece_refresh(c, d); RELOAD();\n    if (!refreshed) return false;")
    return part.replace(b"SPILL(); return;\n", b"SPILL(); return accepted;\n")


def reset(register, check_table=False):
    check = f" && TL32({register}) == 0x10E7404u" if check_table else ""
    return (f"    if (skyrim_ece_nose_commit_selected{check}) {{\n"
            f"        SPILL(); skyrim_ece_commit_reset(c, {register}); RELOAD();\n"
            f"    }}\n").encode()


def at_line(data, marker, *, before=b"", after=b""):
    i = position(data, marker)
    start, end = data.rfind(b"\n", 0, i) + 1, data.index(b"\n", i) + 1
    return insert(data, data[start:end], before=before, after=after)


def transform(unit, address, edit):
    start, end = function_span(unit, address)
    return unit[:start] + edit(unit[start:end]) + unit[end:]


def stage(root, staged):
    original, result = {}, {}
    for name, pin in ORIGINAL.items():
        data = (root / "gen" / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != pin:
            raise ValueError(f"{name}: ECE commit requires the original Classic lift")
        original[name] = data
        base = staged.get(name, data)
        if hashlib.sha256(base).hexdigest() not in BASES[name]:
            raise ValueError(f"{name}: ECE commit requires the reviewed prior stages")
        result[name] = insert(base, PRELUDE, after=DECLARATION)

    # Any same-address reuse, stack removal, new activation, or race/sex
    # selection invalidates a previous confirmation. Reset is never open.
    for name, address in (("exe_185.c", "8817C0"), ("exe_186.c", "886C70")):
        result[name] = transform(result[name], address,
            lambda f: insert(f, f"L_{address}:\n".encode(), after=reset("ecx")))
    for address, reg, field in (("886F40", "esi", "E4"), ("887000", "esi", "E4"),
                                ("887120", "edi", "F4")):
        result["exe_186.c"] = transform(result["exe_186.c"], address,
            lambda f: at_line(f, f"TS32((uint32_t)({reg} + 0x{field}u),".encode(), after=reset(reg)))
    dispatch = result["exe_262.c"]
    for marker, reg in ((b"& (uint32_t)0xFFFFFFBFu), &f)));", "edi"),
                        (b"| (uint32_t)0x40u), &f)));", "eax")):
        dispatch = transform(dispatch, "A5D370",
            lambda f: at_line(f, marker, after=reset(reg, check_table=True)))
    # The retained caller has both the actual vtable and resolved target.
    # A direct 885980 invocation or a forged return slot is insufficient.
    dispatch = transform(dispatch, "A5CD90",
        lambda f: at_line(f, b"M32(esp) = 0xA5CE2Bu;", before=b"""    if (skyrim_ece_nose_commit_selected && edx == 0x10E7404u && eax == 0x885980u &&
        (TL8(ecx + 0x10u) & 0x40u)) {
        SPILL(); ece_retained(c, ecx); RELOAD();
    }
"""))
    vertex = vertex_visitor(root / "gen") + HELPER.with_name("ece_vertex_scratch.c.in").read_bytes()
    stock = original["exe_185.c"]
    actor = refresh((root / "gen" / "exe_131.c").read_bytes())
    result["exe_262.c"] = insert(dispatch, DECLARATION,
                                 after=b"#include <math.h>\n#define ECE_HAS_VERTEX_VISITOR 1\n" + vertex + HELPER.read_bytes() + publish(stock) + actor + finish(stock))
    # Original ECE replays saved face data through the ordinary PlayBink
    # native. Older hosts and actual movies take the unmodified stock path.
    quest_unit = "exe_203.c"
    quest = (root / "gen" / quest_unit).read_bytes()
    if quest_unit in staged or hashlib.sha256(quest).hexdigest() != "d82de496f7f9b698300a10c95beeecad1b9d67e75eb28beac11f2f5cafd31d4d":
        raise ValueError("Unreviewed Classic PlayBink native")
    quest = insert(quest, PRELUDE, after=b'#include "PcGuestEceEdit.h"\n')
    result[quest_unit] = transform(quest, "8F0A70", lambda f: insert(f, b"L_8F0A70:\n", after=b"""    if (skyrim_ece_nose_commit_selected) {
        SPILL();
        bool restored = skyrim_ece_nose_commit_notify(c, SkyrimEceCommitQuestRestore, 0, NULL);
        RELOAD();
        if (restored) { esp += 4; SPILL(); return; }
    }
"""))
    result.update(stage_world(root,staged))
    result.update(stage_body(root, result, staged))
    result.update(stage_task_queue(root, staged))
    return result
