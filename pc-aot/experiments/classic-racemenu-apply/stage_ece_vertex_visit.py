# SPDX-License-Identifier: GPL-3.0-only
"""Generate the scoped part visitor from the owned, original Classic bodies."""
import csv
import hashlib
from pathlib import Path
from stage_slider import function_span
from stage_ece_nose_witness import DIGESTS


def replace(data, old, new):
    if data.count(old) != 1:
        raise ValueError("Vertex visitor requires a unique, reviewed call")
    return data.replace(old, new, 1)


def part_size_filter():
    """A cheap constructor prefilter. The host proves actual part identity and resource bytes."""
    inventory = Path(__file__).resolve().parents[2] / "ios/runtime-port/ece_part_identities.h"
    sizes = {996, 176, 141, 102, 150, 151}  # The six original stock sources.
    for line in inventory.read_text(encoding="ascii").splitlines():
        if line.startswith("ECE_EXTRA_PART("):
            if not line.endswith(")"):
                raise ValueError("Invalid part identity")
            row, = csv.reader([line[len("ECE_EXTRA_PART("):-1]], skipinitialspace=True)
            if len(row) != 12 or not 1 <= int(row[6]) <= 996:
                raise ValueError("Unsupported geometry size in part inventory")
            sizes.add(int(row[6]))
    # A bit test bounds CPU work, including non-player actors. This filter
    # grants no access to an actor, resource, or geometry object.
    words = [0] * (max(sizes) // 32 + 1)
    for n in sizes:
        words[n // 32] |= 1 << (n % 32)
    data = ",".join(f"0x{word:08x}u" for word in words)
    return (f"static inline bool ece_vertex_part_size(uint32_t n) {{\n"
            f"    static const uint32_t counts[] = {{{data}}};\n"
            f"    return n <= {max(sizes)}u && ((counts[n >> 5] >> (n & 31u)) & 1u);\n}}\n").encode("ascii")


def bodies(gen):
    originals = {}
    for name, addresses in (("exe_67.c", ("5A4070", "5A5B70")), ("exe_68.c", ("5A75F0",))):
        unit = (gen / name).read_bytes()
        if hashlib.sha256(unit).hexdigest() != DIGESTS[name]:
            raise ValueError(f"{name}: vertex visitor requires the original Classic lift")
        for addr in addresses:
            start, end = function_span(unit, addr)
            originals[addr] = unit[start:end]
    select = replace(originals["5A75F0"], b"void f_5A75F0(CPU *c)", b"static void ece_visit_record(CPU *c, EceVertexVisit *v)")
    site = b"SPILL(); f_5A7570(c); RELOAD();\n"
    # With a mismatch, let stock execute its normal missing-record cleanup.
    # This invocation must never substitute another actor's original deltas.
    select = replace(select, site, site + b"""    if (v && !v->consumed && v->cpu == c && v->actor && M32(0x1B2E8E4u) == v->actor &&
        M32(esp + 0x10u) == 0x5A5C79u && M32(esp + 0x20u) == 1u &&
        v->geometry && M32(esp + 0x18u) == v->geometry && v->model_data &&
        M32(v->geometry + 0xB0u) == v->model_data && M16(v->model_data + 8u) == v->vertices &&
        v->tri && esi == v->tri && eax && eax == v->record && v->name &&
        M32(eax) == v->name && M32(esp + 0x14u) && M32(M32(esp + 0x14u)) == v->name &&
        v->replacement && v->replacement != eax && M32(v->replacement) == v->name &&
        ece_vertex_part_size(v->vertices) && !memcmp(MEM + v->name, "NoseType33", sizeof "NoseType33") &&
        M32(v->replacement + 4u) == 0 && M32(v->replacement + 8u) &&
        M32(v->replacement + 0xCu) == 3u * v->vertices && M32(v->replacement + 0x10u) == 3u * v->vertices &&
        M32(v->replacement + 0x20u) == 0 && M32(v->replacement + 0x18u) == v->vertices && M32(v->replacement + 0x1Cu) == v->vertices) {
        v->consumed = true;
        eax = v->replacement;
    } else {
        eax = 0;
    }
""")
    part = replace(originals["5A5B70"], b"void f_5A5B70(CPU *c)", b"static void ece_visit_locked_part(CPU *c, EceVertexVisit *v)")
    site = b"M32(esp) = 0x5A5C79u; SPILL(); f_5A75F0(c); RELOAD();"
    part = replace(part, site, site.replace(b"f_5A75F0(c)", b"ece_visit_record(c, v)"))
    head = replace(originals["5A4070"], b"void f_5A4070(CPU *c)", b"void ece_vertex_visit_part(CPU *c, EceVertexVisit *v)")
    # Validate the *entry* face and part before passing our context down.
    # Use a null context on mismatch to preserve all stock cleanup.
    head = replace(head, b"L_5A4070:\n", b"""    if (!v || v->cpu != c || !v->face || !v->part ||
        v->face != M32(esp + 4u) || v->part != M32(esp + 8u)) v = NULL;
L_5A4070:
""")
    site = b"M32(esp) = 0x5A4133u; SPILL(); f_5A5B70(c); RELOAD();"
    head = replace(head, site, site.replace(b"f_5A5B70(c)", b"ece_visit_locked_part(c, v)"))
    header = Path(__file__).with_name("ece_vertex_visit.h").read_bytes().replace(b"#pragma once", b"")
    return b'#include <string.h>\n' + header + b'\n' + part_size_filter() + select + part + head


def stage_world(root, staged):
    """Observe an initialized FOD only after stock's unlock; retire before freeing."""
    gen = root / "gen"
    result = {}
    declarations = b"""#include "PcGuestEceEdit.h"
void skyrim_ece_fod_changed(CPU *, uint32_t, uint32_t, bool);
void skyrim_ece_player_scene(CPU *, uint32_t);
"""
    for name, pin in (("exe_68.c", DIGESTS["exe_68.c"]),
                      ("exe_138.c", "8603ffc237c9f501d53c18b2090458cac13c8f5dc854398b9e610d0e5d0fe822")):
        original = (gen/name).read_bytes()
        if hashlib.sha256(original).hexdigest()!=pin:
            raise ValueError(f"{name}: world vertices require the original Classic lift")
        target = staged.get(name,original)
        addresses = ("5A7650","5A7820") if name=="exe_68.c" else ("75CFB0",)
        for address in addresses:
            begin,end=function_span(original,address)
            stock=original[begin:end]
            if address=="5A7650":
                # ESP at the entry identifies the constructing shape; EBP is
                # reused for a vertex count before the end of this function.
                body=replace(stock,b"L_5A7650:\n",b"    const uint32_t ece_shape = M32(esp + 4u);\nL_5A7650:\n")
                tail=b"TS32((uint32_t)(ecx + 0x4ACu), (uint32_t)(eax));\n    eax = (uint32_t)(esi);"
                body=replace(body,tail,tail+b"""
    if (skyrim_ece_nose_commit_selected && ece_vertex_part_size(TL32(esi + 0x14u)) && TL32(esi + 0xCu)) {
        SPILL(); skyrim_ece_fod_changed(c,ece_shape,esi,true); RELOAD();
    }
""")
            elif address=="5A7820":
                site=b"L_5A7820:\n"
                body=replace(stock,site,site+b"""    if (skyrim_ece_nose_commit_selected) {
        SPILL(); skyrim_ece_fod_changed(c,0,ecx,false); RELOAD();
    }
""")
            else:
                # Save the identity receiving 734F50. Do not call the
                # host inside that function: its caller still holds the
                # scene-update critical section 1B398D4 until 75CFFC.
                update=b"    esp -= 4; M32(esp) = 0x75CFE0u; SPILL(); f_734F50(c); RELOAD();"
                body=replace(stock,update,b"    const uint32_t ece_player = ecx;\n"+update)
                released=next(line for line in stock.splitlines(True) if b"0x75CFFCu;" in line)
                body=replace(body,released,released+b"""    if (skyrim_ece_nose_commit_selected && ece_player && ece_player == TL32(0x1B2E8E4u)) {
        SPILL(); skyrim_ece_player_scene(c,ece_player); RELOAD();
    }
""")
            target=replace(target,stock,body)
        result[name]=replace(target,b'#include "lift_prelude.h"\n',
                             b'#include "lift_prelude.h"\n'+declarations+(part_size_filter() if name=="exe_68.c" else b""))
    return result
