/* SPDX-License-Identifier: GPL-3.0-only */
#include "funcs_exe.h"
#include "lift_prelude.h"

#include <assert.h>

enum {
    SOURCE_ACTOR = 0x1000, SOURCE_NPC = 0x2000, TARGET_ACTOR = 0x3000, TARGET_NPC = 0x4000,
    SCENE_SLOT = 0x5000, ACTOR_VTABLE = 0x6000, SCENE_LOOKUP = 0x10,
    WRITER = 0x7000, READER = 0x8000, STACK = 0x9000,
    ACTOR_BASE = 0x24, NPC_WEIGHT = 0x12C, NPC_BYTES = 0x164
};

static uint8_t memory[STACK + 0x100];
uint8_t *MEM = memory;
static uint8_t weight_wire[4];
static unsigned writes, reads, lookups;

void test_save_weight(CPU *c);
void test_load_weight(CPU *c);

void f_686E30(CPU *c) {
    uint32_t sp = c->r[4];
    assert(!writes++ && c->r[1] == WRITER && M32(sp + 4) == STACK + 0x34);
    assert(M32(sp + 8) == 4 && M32(sp + 12) == 4 && !M32(sp + 16));
    memcpy(weight_wire, MEM + M32(sp + 4), sizeof weight_wire);
    c->r[4] += 20;
}

void f_685E20(CPU *c) {
    uint32_t sp = c->r[4];
    assert(!reads++ && c->r[1] == READER && M32(sp + 4) == STACK + 0x2C);
    assert(M32(sp + 8) == 4 && M32(sp + 12) == 4);
    memcpy(MEM + M32(sp + 4), weight_wire, sizeof weight_wire);
    c->r[4] += 16;
}

/* A freshly restored actor has no loaded scene node in this fixture.
 * Still observe the original lookup of each perspective on weight changes. */
void rt_call_ic(CPU *c, uint32_t address, const FnEntry **cache) {
    (void)cache;
    uint32_t sp = c->r[4];
    assert(address == SCENE_LOOKUP && c->r[1] == TARGET_ACTOR);
    assert(lookups < 2 && M32(sp + 4) == lookups++);
    c->r[0] = SCENE_SLOT;
    c->r[4] += 8;
}

void f_46D690(CPU *c) {
    (void)c;
    assert(!"unexpected attempt to refresh an absent scene node");
}

static uint32_t check_weight(float saved, float before) {
    memset(MEM + SOURCE_NPC, 0x5A, NPC_BYTES);
    memset(MEM + TARGET_NPC, 0xA5, NPC_BYTES);
    MF32(SOURCE_NPC + NPC_WEIGHT) = saved;
    MF32(TARGET_NPC + NPC_WEIGHT) = before;
    uint8_t source[NPC_BYTES], expected[NPC_BYTES];
    memcpy(source, MEM + SOURCE_NPC, sizeof source);
    memcpy(expected, MEM + TARGET_NPC, sizeof expected);
    memcpy(expected + NPC_WEIGHT, source + NPC_WEIGHT, sizeof weight_wire);
    writes = reads = lookups = 0;
    CPU writer = {0}, reader = {0};
    writer.r[4] = reader.r[4] = STACK;
    writer.r[6] = WRITER;
    writer.r[7] = SOURCE_ACTOR;
    reader.r[6] = TARGET_ACTOR;
    reader.r[7] = READER;

    test_save_weight(&writer);
    assert(writes == 1 && writer.r[4] == STACK && writer.top == 0);
    assert(!memcmp(weight_wire, source + NPC_WEIGHT, sizeof weight_wire));
    test_load_weight(&reader);
    assert(reads == 1 && reader.r[4] == STACK && reader.top == 0);
    assert(lookups == (saved == before ? 0u : 2u));
    assert(!memcmp(MEM + SOURCE_NPC, source, sizeof source));
    assert(!memcmp(MEM + TARGET_NPC, expected, sizeof expected));
    return M32(TARGET_NPC + NPC_WEIGHT);
}

int main(void) {
    M32(SOURCE_ACTOR + ACTOR_BASE) = SOURCE_NPC;
    M32(TARGET_ACTOR + ACTOR_BASE) = TARGET_NPC;
    M32(TARGET_ACTOR) = ACTOR_VTABLE;
    M32(ACTOR_VTABLE + 0x1F8) = SCENE_LOOKUP;
    assert(check_weight(0, 100) == 0);
    assert(check_weight(100, 0) == 0x42C80000u);
    assert(check_weight(37.5f, 75) == 0x42160000u);
    assert(check_weight(37.5f, 37.5f) == 0x42160000u);
    return 0;
}
