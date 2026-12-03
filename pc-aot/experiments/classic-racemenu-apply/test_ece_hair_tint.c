/* SPDX-License-Identifier: GPL-3.0-only */
#include "funcs_exe.h"
#include "lift_prelude.h"

#include <assert.h>
#include <stdbool.h>

enum {
    ROOT = 0x1000, CHILDREN = 0x1100, HAIR_GEOMETRY = 0x1200, OTHER_GEOMETRY = 0x1300,
    GEOMETRY_VTABLE = 0x1400, ROOT_VTABLE = 0x1500, PROPERTY_VTABLE = 0x1600,
    MATERIAL_VTABLE = 0x1700, HAIR_PROPERTY = 0x1800, OTHER_PROPERTY = 0x1900,
    HAIR_MATERIAL = 0x2000, OTHER_MATERIAL = 0x2100, TINT = 0x2200, TINT_SLOT = 0x2300,
    STACK = 0x4000, MATERIAL_BYTES = 0x80,
    AS_GEOMETRY = 1, AS_NODE, GET_PROPERTY_TYPE, GET_SHADER_TYPE, LIGHTING_RTTI = 0x1BA82E0
};

static uint8_t memory[STACK + 0x100];
uint8_t *MEM = memory;
static bool has_lighting_property;
static unsigned hair_shader_type, geometry_queries, node_queries, property_queries, material_queries;

/* Only the scene/type queries are authored. Traversal, eligibility checks,
 * and RGB writes execute the pinned game functions. */
void rt_call_ic(CPU *c, uint32_t address, const FnEntry **cache) {
    (void)cache;
    uint32_t self = c->r[1];
    switch (address) {
    case AS_GEOMETRY:
        assert(self == ROOT || self == HAIR_GEOMETRY || self == OTHER_GEOMETRY);
        ++geometry_queries;
        c->r[0] = self == ROOT ? 0 : self;
        break;
    case AS_NODE:
        assert(self == ROOT);
        ++node_queries;
        c->r[0] = self;
        break;
    case GET_PROPERTY_TYPE:
        assert(self == HAIR_PROPERTY || self == OTHER_PROPERTY);
        ++property_queries;
        c->r[0] = self == OTHER_PROPERTY || has_lighting_property ? LIGHTING_RTTI : 0;
        break;
    case GET_SHADER_TYPE:
        assert(self == HAIR_MATERIAL || self == OTHER_MATERIAL);
        ++material_queries;
        c->r[0] = self == HAIR_MATERIAL ? hair_shader_type : 5;
        break;
    default:
        assert(!"unexpected virtual call");
    }
    c->r[4] += 4;
}

static void apply(uint32_t model) {
    CPU c = {0};
    geometry_queries = node_queries = property_queries = material_queries = 0;
    c.r[4] = STACK;
    M32(STACK + 4) = model;
    M32(STACK + 8) = TINT_SLOT;
    f_5A9890(&c);
    assert(c.r[4] == STACK + 4 && c.top == 0);
}

int main(void) {
    M32(ROOT) = ROOT_VTABLE;
    M32(ROOT + 0xAC) = CHILDREN;
    M16(ROOT + 0xB2) = 3;
    M32(CHILDREN) = HAIR_GEOMETRY;
    M32(CHILDREN + 4) = 0;
    M32(CHILDREN + 8) = OTHER_GEOMETRY;
    M32(HAIR_GEOMETRY) = M32(OTHER_GEOMETRY) = GEOMETRY_VTABLE;
    M32(ROOT_VTABLE + 0x1C) = M32(GEOMETRY_VTABLE + 0x1C) = AS_GEOMETRY;
    M32(ROOT_VTABLE + 0xC) = AS_NODE;
    M32(HAIR_GEOMETRY + 0xAC) = HAIR_PROPERTY;
    M32(OTHER_GEOMETRY + 0xAC) = OTHER_PROPERTY;
    M32(HAIR_PROPERTY) = M32(OTHER_PROPERTY) = PROPERTY_VTABLE;
    M32(PROPERTY_VTABLE + 0x8) = GET_PROPERTY_TYPE;
    M32(HAIR_PROPERTY + 0x3C) = HAIR_MATERIAL;
    M32(OTHER_PROPERTY + 0x3C) = OTHER_MATERIAL;
    memset(MEM + HAIR_MATERIAL, 0xA5, MATERIAL_BYTES);
    memset(MEM + OTHER_MATERIAL, 0x5A, MATERIAL_BYTES);
    M32(HAIR_MATERIAL) = M32(OTHER_MATERIAL) = MATERIAL_VTABLE;
    M32(MATERIAL_VTABLE + 0x18) = GET_SHADER_TYPE;
    M32(TINT_SLOT) = TINT;
    const float color[] = {1.75f, 0.25f, 0.5f, 0.125f};
    memcpy(MEM + TINT, color, sizeof color);

    uint8_t initial[MATERIAL_BYTES], sibling[MATERIAL_BYTES], expected[MATERIAL_BYTES];
    memcpy(initial, MEM + HAIR_MATERIAL, sizeof initial);
    memcpy(sibling, MEM + OTHER_MATERIAL, sizeof sibling);
    memcpy(expected, initial, sizeof expected);
    memcpy(expected + 0x70, color, 3 * sizeof color[0]);
    has_lighting_property = true;
    hair_shader_type = 6;

    apply(0);
    assert(!geometry_queries && !node_queries && !property_queries && !material_queries);
    assert(!memcmp(MEM + HAIR_MATERIAL, initial, sizeof initial));

    apply(ROOT);
    assert(geometry_queries == 3 && node_queries == 1 && property_queries == 2 && material_queries == 2);
    assert(!memcmp(MEM + HAIR_MATERIAL, expected, sizeof expected));
    assert(!memcmp(MEM + OTHER_MATERIAL, sibling, sizeof sibling));
    assert(!memcmp(MEM + TINT, color, sizeof color));

    memcpy(MEM + HAIR_MATERIAL, initial, sizeof initial);
    hair_shader_type = 7;
    apply(HAIR_GEOMETRY);
    assert(geometry_queries == 1 && !node_queries && property_queries == 1 && material_queries == 1);
    assert(!memcmp(MEM + HAIR_MATERIAL, initial, sizeof initial));

    hair_shader_type = 6;
    has_lighting_property = false;
    apply(HAIR_GEOMETRY);
    assert(geometry_queries == 1 && property_queries == 1 && !material_queries);
    assert(!memcmp(MEM + HAIR_MATERIAL, initial, sizeof initial));

    has_lighting_property = true;
    M32(HAIR_PROPERTY + 0x3C) = 0;
    apply(HAIR_GEOMETRY);
    assert(geometry_queries == 1 && property_queries == 1 && !material_queries);
    assert(!memcmp(MEM + HAIR_MATERIAL, initial, sizeof initial));
    return 0;
}
