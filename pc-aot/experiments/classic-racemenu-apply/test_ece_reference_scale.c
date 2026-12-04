/* SPDX-License-Identifier: GPL-3.0-only */
#include "funcs_exe.h"
#include "lift_prelude.h"
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

void test_write_scale(CPU *c);
void test_read_scale(CPU *c);

enum {
    ORIGINAL = 0x10000, RELOADED = 0x11000, VTABLE = 0x12000,
    WRITER = 0x13000, READER = 0x14000, READER_VTABLE = 0x15000, STACK = 0x16000,
    FIRST_ROOT = 0x18000, THIRD_ROOT = 0x19000,
    SCALE = 0x50, SCALE_CHANGED = 0x10, PLAYER = 0x13,
    MARK = 1, BIPED_ROOT = 2, SAVE_FORMAT = 3,
    PLAYER_GLOBAL = 0x1B2E8E4, PERCENT_FLOAT = 0x1077374, HALF_FLOAT = 0x107ACB0
};

uint8_t *MEM;
static unsigned marked, first_person, third_person;
static bool loaded_scene;
static unsigned refreshes;
static uint8_t wire[sizeof(float)];
static size_t written, read;
static bool parsed_scale;
static unsigned dispatched_scales;

/* At the normal console dispatch boundary, the 'player.' prefix has already
 * been resolved by the parser. Exercise the real callback with this reference. */
void f_514830(CPU *c) {
    const uint32_t sp = c->r[4];
    assert(M32(sp + 16) == ORIGINAL);
    const uint32_t output = M32(sp + 32);
    assert(output == STACK - 4);
    if (parsed_scale) MF32(output) = 1.25f;
    c->r[0] = parsed_scale;
    c->r[4] += 4;
}

void f_6A2CD0(CPU *c) {
    const uint32_t sp = c->r[4];
    assert(parsed_scale && !dispatched_scales);
    assert(M32(sp + 4) == M32(0x1B38308) && M32(sp + 8) == 0x113C);
    assert(M32(sp + 12) == ORIGINAL && MF64(sp + 16) == 1.25);
    dispatched_scales++;
    c->r[4] += 4;
}

/* Authored instance dispatch. The stock routine chooses the change mask
 * and independently resolves the two roots. */
void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    uint32_t sp = c->r[4];
    if (target == SAVE_FORMAT) {
        assert(c->r[1] == READER);
        c->r[0] = 74; // LE standard binary32 field.
        c->r[4] += 4;
        return;
    }
    assert(c->r[1] == M32(PLAYER_GLOBAL));
    if (target == MARK) {
        assert(M32(sp + 4) == SCALE_CHANGED);
        marked |= M32(sp + 4);
        c->r[0] = 0;
    } else {
        assert(target == BIPED_ROOT);
        const uint32_t first = M32(sp + 4);
        assert(first <= 1);
        first_person += first;
        third_person += !first;
        c->r[0] = loaded_scene ? (first ? FIRST_ROOT : THIRD_ROOT) : 0;
    }
    c->r[4] += 8;
}

void f_686E30(CPU *c) {
    uint32_t sp = c->r[4];
    assert(c->r[1] == WRITER && written == 0 && M32(sp + 8) == sizeof wire);
    assert(M32(sp + 12) == sizeof wire && M32(sp + 16) == 0);
    memcpy(wire, MEM + M32(sp + 4), sizeof wire);
    written = sizeof wire;
    c->r[4] += 20;
}

void f_685E20(CPU *c) {
    uint32_t sp = c->r[4];
    assert(c->r[1] == READER && written == sizeof wire && read == 0 && M32(sp + 8) == sizeof wire);
    assert(M32(sp + 12) == sizeof wire);
    memcpy(MEM + M32(sp + 4), wire, sizeof wire);
    read = sizeof wire;
    c->r[4] += 16;
}

/* The fixture supplies the range-checked positive scale unchanged at the
 * stock math boundary. A real scene refresh is outside this test. */
void f_F531CC(CPU *c) {
    uint32_t sp = c->r[4];
    double value = MF64(sp + 4);
    double expected=(double)M16(ORIGINAL + SCALE)/100.0;
    if (!refreshes && expected>1) expected=1; /* LE caps the first-person root. */
    assert(loaded_scene && fabs(value-expected)<0.00001);
    fpush(c, value);
    c->r[4] += 4;
}

void f_AAF320(CPU *c) {
    assert(loaded_scene && refreshes < 2);
    const uint32_t expected = refreshes ? THIRD_ROOT : FIRST_ROOT;
    assert(c->r[1] == expected);
    const uint32_t update = M32(c->r[4] + 4);
    assert(M32(update) == 0 && M32(update + 4) == 0);
    ++refreshes;
    c->r[4] += 8;
}

#define UNREACHED(address) void f_##address(CPU *c) { (void)c; abort(); }
UNREACHED(5606A0)
UNREACHED(6A96D0)
UNREACHED(685F70)
#undef UNREACHED

static CPU run_context(uint32_t actor) {
    M32(PLAYER_GLOBAL) = actor;
    marked = first_person = third_person = 0;
    refreshes = 0;
    return (CPU){.r = {[1] = actor, [4] = STACK}, .fpu_cw = 0x37f};
}

static void set_scale(float value, unsigned percent, uint32_t expected_mark) {
    CPU c = run_context(ORIGINAL);
    MF32(STACK + 4) = value;
    f_4D7A50(&c);
    assert(c.r[4] == STACK + 8 && c.top == 0 && c.fpu_cw == 0x37f);
    assert(M16(ORIGINAL + SCALE) == percent && marked == expected_mark);
    assert(first_person == 1 && third_person == 1);
}

static void round_trip(float input, unsigned percent) {
    const float expected = (float)percent / 100.f;
    M16(ORIGINAL + SCALE) = 100;
    M16(RELOADED + SCALE) = 100;
    M16(ORIGINAL + SCALE + 2) = M16(RELOADED + SCALE + 2) = 0x7ba5;
    set_scale(input, percent, SCALE_CHANGED);
    const uint32_t change = marked;
    set_scale(input, percent, 0);

    assert(M16(ORIGINAL + SCALE + 2) == 0x7ba5);
    CPU c = run_context(ORIGINAL);
    f_4D5230(&c);
    assert(c.r[4] == STACK + 4 && c.st[c.top & 7] == expected);

    c = run_context(ORIGINAL);
    c.r[6] = WRITER;
    c.r[7] = ORIGINAL;
    written = 0;
    M32(WRITER + 0x13) = 0x20;
    test_write_scale(&c);
    assert(!written && c.r[4] == STACK);
    M32(WRITER + 0x13) = change;
    test_write_scale(&c);
    assert(written == sizeof wire && c.r[4] == STACK);
    float value;
    memcpy(&value, wire, sizeof value);
    assert(value == expected);

    c = run_context(RELOADED);
    c.r[6] = RELOADED;
    c.r[7] = READER;
    read = 0;
    M32(READER + 0x28) = 0x20;
    test_read_scale(&c);
    assert(!read && !marked && !first_person && !third_person && M16(RELOADED + SCALE) == 100);
    M32(READER + 0x28) = change;
    test_read_scale(&c);
    assert(read == written && marked == SCALE_CHANGED && c.r[4] == STACK);
    assert(first_person == 1 && third_person == 1);
    assert(M16(RELOADED + SCALE) == percent && M16(RELOADED + SCALE + 2) == 0x7ba5);
}

static void refresh_scene(float input, unsigned percent) {
    M16(ORIGINAL + SCALE) = 100;
    MF32(FIRST_ROOT + SCALE) = MF32(THIRD_ROOT + SCALE) = 1.0f;
    M32(FIRST_ROOT + SCALE + 4) = M32(THIRD_ROOT + SCALE + 4) = 0xabcdef;
    loaded_scene = true;
    set_scale(input, percent, SCALE_CHANGED);
    const float reference = (float)percent / 100.f;
    assert(MF32(FIRST_ROOT + SCALE) == (reference < 1.f ? reference : 1.f));
    assert(MF32(THIRD_ROOT + SCALE) == reference && refreshes == 2);
    assert(M32(FIRST_ROOT + SCALE + 4) == 0xabcdef && M32(THIRD_ROOT + SCALE + 4) == 0xabcdef);
    loaded_scene = false;
}

static void console_scale(bool valid) {
    CPU c = run_context(ORIGINAL);
    c.r[6] = RELOADED;  /* unrelated caller register must not be used as the target */
    M32(0x1B38308) = 0x2160;
    M32(STACK + 12) = ORIGINAL;
    parsed_scale = valid;
    dispatched_scales = 0;
    f_51CBD0(&c);
    assert(c.r[4] == STACK + 4 && c.r[6] == RELOADED && !c.top);
    assert((uint8_t)c.r[0] == valid && dispatched_scales == (unsigned)valid);
}

int main(void) {
    MEM = calloc(1, 0x1BC046Cu);
    assert(MEM);
    M32(ORIGINAL) = M32(RELOADED) = VTABLE;
    M32(ORIGINAL + 0x0c) = M32(RELOADED + 0x0c) = PLAYER;
    M32(READER) = READER_VTABLE;
    M32(READER_VTABLE + 4) = SAVE_FORMAT;
    M32(VTABLE + 0x28) = MARK;
    M32(VTABLE + 0x1bc) = BIPED_ROOT;
    MF32(PERCENT_FLOAT) = 100.f;
    MF32(HALF_FLOAT) = 0.5f;
    console_scale(false);
    console_scale(true);
    round_trip(0.4f, 40);
    round_trip(1.6f, 160);
    round_trip(0.7f, 70);
    round_trip(1.125f, 113);
    round_trip(1.3f, 130);
    refresh_scene(0.4f, 40);
    refresh_scene(1.6f, 160);
    refresh_scene(0.7f, 70);
    refresh_scene(1.3f, 130);
    free(MEM);
    return 0;
}
