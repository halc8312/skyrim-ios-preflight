/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_witness.h"
#include "ece_head_geometry.h"

enum { MENU_TICK = 0xA5CE2B, MENU_VTABLE = 0x10E7404, NOSE_CALL = 0x885611, HEAD_CALL = 0x5A48D2,
       PLAYER = 0x1B2E8E4, PLAYER_VTABLE = 0x10D201C, NORD = 0x13746, FEMALE_HEAD = 0x51623,
       RUNTIME_TRI_VTABLE = 0x10BE9D4, DEFAULT_HEAD_VERTICES = 996 };

typedef struct {
    EceNoseRead read;
    EceNoseSourceBegin begin;
    EceNoseSourceFinish finish;
    EceNoseReport report;
    void *context;
    EceNoseWitnessReport output;
    EceHeadPart selected;
    uint32_t menu, actor, preview, race, face, geometry, entry, tri, cached_entry, cached_tri;
    bool applying, head, lookup, looked_up, parse_started, morph, invalid;
} EceWitness;

static _Thread_local EceWitness witness;

bool ece_nose_witness_arm(EceNoseRead read, EceNoseSourceBegin begin, EceNoseSourceFinish finish,
                         EceNoseReport report, void *context) {
    if (witness.read || !read || !report || (!!begin != !!finish)) return false;
    witness = (EceWitness){.read = read, .begin = begin, .finish = finish, .report = report, .context = context};
    return true;
}

static bool field(uint32_t object, uint32_t offset, void *out, size_t size) {
    return object >= 0x10000 && object <= UINT32_MAX - offset - (size - 1) &&
           witness.read(witness.context, object + offset, out, size);
}

static uint32_t word(uint32_t object, uint32_t offset) {
    uint8_t b[4];
    if (!field(object, offset, b, sizeof b)) return 0;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static uint8_t byte(uint32_t object, uint32_t offset) {
    uint8_t b = 0;
    return field(object, offset, &b, sizeof b) ? b : 0;
}

static bool current_player(uint32_t actor, uint32_t preview, uint32_t race, uint32_t race_id) {
    const uint32_t row = word(witness.menu, 0xE4);
    const uint32_t rows = word(witness.menu, 0xCC);
    return actor && word(PLAYER, 0) == actor && word(actor, 0) == PLAYER_VTABLE &&
           row < word(witness.menu, 0xD4) && row <= (UINT32_MAX - rows) / 20 && word(rows, row * 20) == race &&
           word(actor, 0x24) == preview && word(actor, 0x130) == race &&
           byte(preview, 0x12) == 0x2B && (byte(preview, 0x24) & 1) &&
           word(preview, 0xC4) == race &&
           byte(race, 0x12) == 0x0E && word(race, 0x0C) == race_id &&
           word(witness.menu, 0) == MENU_VTABLE && (byte(witness.menu, 0x10) & 0x40) &&
           word(witness.menu, 0xF4) == 1;
}

static bool same_player(void) {
    return current_player(witness.actor, witness.preview, witness.race, NORD);
}

bool ece_nose_argonian_player(uint32_t menu, uint32_t preview, uint32_t race) {
    const uint32_t argonian = 0x13740;
    return menu && menu == witness.menu && !witness.invalid && word(race, 0x0C) == argonian &&
           current_player(word(PLAYER, 0), preview, race, argonian);
}

void ece_nose_witness_disarm(void) {
    witness = (EceWitness){0}; /* Abort without publishing an incomplete scope. */
}

bool ece_nose_menu(uint32_t caller, uint32_t menu) {
    if (!witness.read || caller != MENU_TICK || word(menu, 0) != MENU_VTABLE || !(byte(menu, 0x10) & 0x40))
        return false;
    if (witness.menu) {
        witness.invalid = true;
        return false;
    }
    witness.menu = menu;
    return true;
}

void ece_nose_menu_end(bool active) {
    if (!active || !witness.menu) return;
    if (witness.applying || witness.head || witness.lookup) witness.output.observed_head = false;
    EceWitness finished = witness;
    witness = (EceWitness){0};
    if (!finished.invalid) finished.report(finished.context, finished.output);
}

bool ece_nose_begin(uint32_t menu, uint32_t preview, uint32_t descriptor_race) {
    if (witness.applying) witness.invalid = true;
    if (!witness.menu || witness.menu != menu || witness.applying || witness.output.female_nord) return false;
    /* Never join a second descriptor to a face from a rejected call. */
    if (witness.face) return false;
    witness.actor = word(PLAYER, 0);
    witness.preview = preview;
    witness.race = descriptor_race;
    if (!same_player()) return false;
    witness.output.female_nord = witness.applying = true;
    return true;
}

void ece_nose_end(bool active) {
    if (!active) return;
    if (!witness.applying || witness.head || witness.lookup) witness.output.observed_head = false;
    if (!same_player()) witness.output = (EceNoseWitnessReport){0};
    witness.selected = (EceHeadPart){0};
    witness.applying = false;
}

void ece_nose_face(uint32_t caller, uint32_t menu, uint32_t actor, uint32_t base, uint32_t face) {
    if (witness.applying && caller == NOSE_CALL && menu == witness.menu &&
        actor == witness.actor && base == witness.preview && !witness.face && same_player())
        witness.face = face;
}

static bool female_head(uint32_t part) {
    return byte(part, 0x12) == 0x0C && word(part, 0x0C) == FEMALE_HEAD && word(part, 0x3C) == 1;
}

static bool tri_path(uint32_t path);

void ece_nose_parts(uint32_t base, uint32_t face, uint32_t list, uint32_t count) {
    /* A subsequent visitor cannot borrow an earlier list's selection. */
    witness.selected = (EceHeadPart){0};
    if (!witness.applying || witness.output.layout_checked || base != witness.preview ||
        !face || face != witness.face || !same_player()) return;
    EceHeadLayout layout;
    witness.output.layout_checked = true;
    witness.output.layout_complete = ece_head_layout(witness.read, witness.context, face, list, count, &layout) &&
                                     layout.count != 0;
    if (!witness.output.layout_complete || witness.output.head) return;
    for (unsigned i = 0; i < layout.count; ++i) {
        const EceHeadPart part = layout.parts[i];
        if (!female_head(part.part)) continue;
        if (witness.selected.part || part.vertices != DEFAULT_HEAD_VERTICES || !tri_path(part.tri_path)) {
            witness.selected = (EceHeadPart){0};
            return;
        }
        witness.selected = part;
    }
}

bool ece_nose_head(uint32_t caller, uint32_t face, uint32_t part, uint32_t geometry) {
    if (witness.head) witness.invalid = true;
    if (!witness.applying || witness.head || witness.output.head || caller != HEAD_CALL ||
        !witness.face || face != witness.face || face == geometry || !female_head(part))
        return false;
    if (part != witness.selected.part || geometry != witness.selected.geometry)
        witness.selected = (EceHeadPart){0};
    witness.output.head = witness.head = true;
    witness.output.geometry = geometry != 0;
    witness.geometry = geometry;
    return true;
}

void ece_nose_head_end(bool active) {
    if (!active) return;
    witness.head = false;
    witness.selected = (EceHeadPart){0};
    witness.entry = witness.tri = witness.geometry = witness.cached_entry = witness.cached_tri = 0;
}

static bool equal_string(uint32_t address, const char *expected, bool path) {
    for (uint32_t i = 0;; ++i) {
        char c;
        if (!field(address, i, &c, 1)) return false;
        if (path && c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (path && c == '/') c = '\\';
        if (c != *expected) return false;
        if (!c) return true;
        ++expected;
    }
}

static bool tri_path(uint32_t path) {
    static const char relative[] = "actors\\character\\character assets\\femaleheadchargen.tri";
    static const char rooted[] = "meshes\\actors\\character\\character assets\\femaleheadchargen.tri";
    return equal_string(path, relative, true) || equal_string(path, rooted, true);
}

bool ece_nose_lookup(uint32_t path) {
    if (witness.lookup) witness.invalid = true;
    if (!witness.head || !witness.geometry || witness.lookup || witness.looked_up || !tri_path(path))
        return false;
    if (path != witness.selected.tri_path) witness.selected = (EceHeadPart){0};
    witness.output.selected_path = witness.lookup = witness.looked_up = true;
    return true;
}

void ece_nose_lookup_end(bool active, uint32_t result) {
    if (!active) return;
    witness.lookup = false;
    if (!result || result != witness.entry) witness.entry = witness.tri = 0;
    if (!result || result != witness.cached_entry) witness.cached_entry = witness.cached_tri = 0;
}

void ece_nose_cached(uint32_t entry, uint32_t tri) {
    if (witness.lookup && !witness.invalid) {
        witness.cached_entry = entry;
        witness.cached_tri = tri;
    }
}

uint64_t ece_nose_parse(const struct CPU *cpu, uint32_t path, uint32_t stream) {
    if (!witness.lookup || witness.invalid || witness.parse_started || !witness.begin || !stream) return 0;
    witness.parse_started = true;
    if (!tri_path(path)) return 0;
    return witness.begin(witness.context, cpu, path, stream);
}

bool ece_nose_parsed(const struct CPU *cpu, uint64_t receipt, bool parsed) {
    if (!receipt || !witness.lookup) return false;
    return witness.finish(witness.context, cpu, receipt) && parsed && !witness.invalid;
}

void ece_nose_constructed(bool fresh, uint32_t entry) {
    if (fresh && witness.lookup) {
        const uint32_t tri = word(entry, 0x2C);
        if (tri && word(tri, 0) == RUNTIME_TRI_VTABLE) {
            witness.entry = entry;
            witness.tri = tri;
        }
    }
}

void ece_nose_retiring(uint32_t entry) {
    if (witness.entry == entry) witness.entry = witness.tri = 0;
    if (witness.cached_entry == entry) witness.cached_entry = witness.cached_tri = 0;
}

bool ece_nose_morph(uint32_t tri, uint32_t geometry) {
    if (!witness.head || witness.lookup || witness.morph || !tri || !geometry ||
        geometry != witness.geometry || !witness.output.selected_path)
        return false;
    witness.morph = true;
    witness.output.fresh_tri = tri == witness.tri;
    witness.output.cached_tri = !witness.output.fresh_tri && tri == witness.cached_tri;
    return true;
}

void ece_nose_stock_record(uint32_t name, bool matched, uint32_t entry, uint32_t tri) {
    if (!witness.morph || !matched ||
        !(equal_string(name, "NoseUp", false) || equal_string(name, "NoseDown", false))) return;
    witness.output.morph_record = true;
    const EceHeadPart *head = &witness.selected;
    if (!entry || !tri || !head->part || !witness.applying || !witness.head ||
        witness.invalid || witness.lookup || !same_player()) return;
    if (!(witness.output.fresh_tri && entry == witness.entry && tri == witness.tri) &&
        !(witness.output.cached_tri && entry == witness.cached_entry && tri == witness.cached_tri)) return;

    /* Check the same selected part while the stock caller still holds the
     * geometry and TRI. A complete layout alone does not identify this head. */
    uint32_t geometry;
    witness.output.observed_head =
        female_head(head->part) && word(head->part, 0x7C) == head->tri_path && tri_path(head->tri_path) &&
        ece_head_geometry(witness.read, witness.context, witness.face, word(head->part, 0x94), &geometry) &&
        geometry == head->geometry && word(geometry, 0xB0) == head->model_data &&
        (uint16_t)word(head->model_data, 8) == head->vertices;
}

void ece_nose_morph_record(bool active, uint32_t name, bool matched) {
    if (active) ece_nose_stock_record(name, matched, 0, 0);
}
