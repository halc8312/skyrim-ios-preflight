/* SPDX-License-Identifier: GPL-3.0-only
 * The retained dispatch, readiness gate, GFx serialization/invoke protocol,
 * TESNPC marker and actor update are from the reviewed lift. Resource,
 * allocator, VM, change map and renderer backing are authored. The separate
 * edit and vertex fixtures exercise actual stock deformation. */
#include "funcs_exe.h"
#include "lift_prelude.h"
#include "rt.h"
#include "PcGuestEceEdit.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

enum {
    MENU = 0x20000, ROW = 0x21000, TABLE = 0x22000, NOSE = TABLE + 0x134,
    PLAYER = 0x23000, BASE = 0x24000, LABEL = 0x25000, MANAGER = 0x26000, LIST = 0x27000,
    MOVIE = 0x28000, VIEW = 0x2B000, VT = 0x2C000, SUB = 0x2D000, HEAP = 0x2E000, PACKET = 0x2F000,
    ENV = 0x31000, VM_STACK = 0x32000, STRINGS = 0x33000, STRING = 0x34000, RESULT = 0x35000,
    TLS = 0x36000, DATA = 0x37000, SAVES = 0x38000, CHANGES = 0x39000, SCENE = 0x3A000,
    STACK = GUEST_STACK_BASE + 0x20000, MENU_TABLE = 0x10E7404,
    GET_ENV = 1, FREE_ARRAY, GET_NULL, NO_SCENE, OTHER_TICK
};
enum {
    ACCEPT, DISABLED, WRONG_TABLE, WRONG_CALLBACK, HIDDEN, RACE_BUSY, SEX_BUSY, UNSELECTED,
    UNREADY, DUPLICATE, TOO_MANY, UNINITIALIZED, REFUSED, NESTED, RESET, CHANGED, STALE,
    BAD_PACKET, UI_FAILURE, SUPPRESSED, NO_MODEL, SYNC, ZERO_VALUE,
    FACE, FACE_BAD_FIELD, FACE_PARTIAL_FIELD, CASES
};
uint8_t *MEM;
bool skyrim_ece_nose_commit_selected;
static CPU cpu;
static int mode;
static unsigned ticks, edits, published, marks, changes, updates, end, failures, reports, frees, returned, resets;
void skyrim_ece_commit_reset(CPU *, uint32_t);

bool skyrim_ece_nose_commit_notify(CPU *c, enum SkyrimEceCommitEvent event, uint32_t menu, SkyrimEceCommit *op) {
    assert(c == &cpu && menu == MENU && !returned);
    if (event == SkyrimEceCommitReset) { assert(!op); ++resets; return false; }
    assert(c->r[4] == STACK - 48 && c->r[1] == MENU && M32(DATA + 0x4AC) == 0x43);
    if (event == SkyrimEceCommitSupportsVertex) return false;
    if (event == SkyrimEceCommitSupportsFace) { assert(!op); return mode >= FACE; }
    if (event == SkyrimEceCommitTick || event == SkyrimEceCommitTickFace) {
        assert(!ticks++);
        assert((event == SkyrimEceCommitTickFace) == (mode >= FACE));
        if (mode == RACE_BUSY || mode == SEX_BUSY) { assert(!op); return false; }
        assert(op && !op->ticket);
        *op = (SkyrimEceCommit){.ticket = 789, .actor = PLAYER, .base = BASE, .movie = MOVIE,
            .table = TABLE, .count = mode == TOO_MANY ? 257 : 2, .index = 1};
        const float selected = mode == ZERO_VALUE ? 0.0f : -0.375f;
        memcpy(&op->bits, &selected, sizeof selected);
        if (event == SkyrimEceCommitTickFace) {
            SkyrimEceFaceCommit *face = (SkyrimEceFaceCommit *)op;
            face->fields = 2;
            face->edit[0] = (SkyrimEceCommitField){.field = 0, .index = mode == FACE_BAD_FIELD};
            const float first = 0.625f;
            memcpy(&face->edit[0].bits, &first, sizeof first);
            face->edit[1] = (SkyrimEceCommitField){.field = 1, .index = 1, .bits = op->bits};
        }
        return mode != UNSELECTED;
    }
    assert(op && op->ticket == 789 && op->index == 1 && op->actor == PLAYER);
    if (event == SkyrimEceCommitFailed) { ++failures; return true; }
    if (event == SkyrimEceCommitDispatch) {
        assert(!edits++);
        if (mode == REFUSED) return false;
        M32(NOSE + 0x12C) = op->bits;
        if (mode == FACE) MF32(TABLE + 0x12C) = 0.625f;
        if (mode == RESET) skyrim_ece_commit_reset(c, menu);
        if (mode == CHANGED) MF32(TABLE + 0x12C) += 1;
        if (mode == NESTED) {
            CPU saved = *c;
            c->r[1] = MANAGER;
            c->r[4] -= 4;
            f_A5CD90(c);
            *c = saved;
        }
        return true;
    }
    assert(edits == 1 && op->bits == M32(NOSE + 0x12C));
    if (event == SkyrimEceCommitCurrent) return mode != STALE;
    if (event == SkyrimEceCommitUI) { assert(published == 1 && reports++ == 0); return true; }
    if (event == SkyrimEceCommitMark) { assert(changes == 1 && reports++ == 1); return true; }
    if (event == SkyrimEceCommitActor) { assert(updates == 1 && reports++ == 2); return true; }
    assert(event == SkyrimEceCommitEnd && reports == 3);
    ++end; return true;
}

void rt_call_ic(CPU *c, uint32_t fn, const FnEntry **cache) {
    (void)cache;
    uint32_t sp = c->r[4];
    switch (fn) {
    case 0x885980: case OTHER_TICK:
        assert(c->r[1] == MENU && M32(sp) == 0xA5CE2B && M32(sp + 4) == 11 && M32(sp + 8) == 22);
        if (sp == STACK - 52) ++returned;
        c->r[4] += 12; break;
    case 0x844270: f_844270(c); break;
    case GET_ENV: assert(c->r[1] == VIEW); c->r[0] = ENV; c->r[4] += 4; break;
    case FREE_ARRAY: assert(M32(sp + 4) == PACKET); ++frees; c->r[4] += 8; break;
    case 0x55B970:
        assert(c->r[1] == BASE && M32(sp + 4) == 0x800 && reports == 1 && !marks++);
        f_55B970(c); break;
    case GET_NULL: c->r[0] = SCENE; c->r[4] += 4; break;
    case NO_SCENE: c->r[0] = 0; c->r[4] += 8; break;
    default: abort();
    }
}

#define SKIP(fn, n) void f_##fn(CPU *c) { c->r[4] += n; }
#define UNEXPECTED(fn) void f_##fn(CPU *c) { (void)c; abort(); }
SKIP(691620, 4) SKIP(A49AF0, 4) SKIP(A49B50, 4) SKIP(9241A0, 4)
SKIP(F570C0, 4) SKIP(92A4B0, 4) SKIP(71F520, 8)
UNEXPECTED(4145F0) UNEXPECTED(44D270) UNEXPECTED(46D690) UNEXPECTED(46DAA0)
UNEXPECTED(4C0CB0) UNEXPECTED(6FD1A0) UNEXPECTED(87EB90) UNEXPECTED(921DA0)
UNEXPECTED(922270) UNEXPECTED(922310) UNEXPECTED(922660) UNEXPECTED(925FE0)
UNEXPECTED(928A60) UNEXPECTED(970FD0) UNEXPECTED(971240) UNEXPECTED(A487B0)

void f_A5E240(CPU *c) {
    uint32_t copy = c->r[1];
    assert(M32(c->r[4] + 4) == MANAGER + 0x94);
    M32(copy + 4) = LIST; M32(copy + 12) = 1; c->r[4] += 8;
}
void f_842AC0(CPU *c) {
    uint32_t array = c->r[1], size = M32(c->r[4] + 8);
    assert(size == M32(array + 4) + 1 && size <= 17);
    M32(array) = PACKET; M32(array + 4) = size; M32(array + 8) = 17;
    if (size == 17 && mode == BAD_PACKET) MF64(PACKET + 14 * 16 + 8) = 0.5;
    c->r[4] += 12;
}
void f_923B50(CPU *c) {
    assert(M32(c->r[4] + 4) == PACKET && M32(c->r[4] + 8) == 17);
    c->r[4] += 4;
}
void f_920950(CPU *c) {
    memcpy(MEM + M32(c->r[4] + 8), MEM + M32(c->r[4] + 4), 16); c->r[4] += 12;
}
void f_929F40(CPU *c) {
    memcpy(MEM + c->r[1], MEM + M32(c->r[4] + 4), 16); c->r[4] += 8;
}
void f_958290(CPU *c) {
    assert(c->r[1] == VIEW && M32(c->r[4] + 4) == 0x1102168 && M32(c->r[4] + 12) == 17);
    uint32_t top = M32(ENV + 8);
    assert(M32(top + 4) == 4 && M32(top + 8) == 0x10E7464);
    assert(MF64(top - 6 * 16 + 8) == (mode == FACE ? 0.625 : 0.5) &&
           MF64(top - 14 * 16 + 8) == MF32(NOSE + 0x12C));
    assert(MF64(top - 2 * 16 + 8) == -1 && MF64(top - 8 * 16 + 8) == UINT32_MAX);
    ++published;
    c->r[0] = mode != UI_FAILURE; c->r[4] += 16;
}
void f_92AC40(CPU *c) { M32(M32(c->r[4] + 4)) = STRING; c->r[4] += 20; }
void f_44D240(CPU *c) { assert(c->r[1] == PLAYER); c->r[0] = BASE; c->r[4] += 4; }
void f_676FA0(CPU *c) {
    assert(c->r[1] == CHANGES && M32(c->r[4] + 4) == 7 && M32(c->r[4] + 8) == 0x800);
    ++changes; c->r[4] += 12;
}
void f_4D52C0(CPU *c) { assert(c->r[1] == PLAYER); c->r[0] = mode == NO_MODEL ? 0 : SCENE; c->r[4] += 4; }
void f_6F3590(CPU *c) { c->r[0] = mode != SYNC; c->r[4] += 4; }
void f_6AE350(CPU *c) { c->r[0] = 1; c->r[4] += 4; }
void f_6A3B30(CPU *c) { assert(M32(c->r[4] + 4) == PLAYER); ++updates; c->r[4] += 8; }
void f_7031A0(CPU *c) { assert(M32(c->r[4] + 4) == PLAYER); ++updates; c->r[4] += 8; }

static void setup(void) {
    skyrim_ece_nose_commit_selected = mode != DISABLED;
    cpu = (CPU){0}; cpu.fs_base = GUEST_TEB_BASE; cpu.r[4] = STACK; cpu.r[1] = MANAGER;
    ticks = edits = published = marks = changes = updates = end = failures = reports = frees = returned = resets = 0;
    M32(GUEST_TEB_BASE + 0x2C) = TLS; M32(TLS) = DATA;
    M32(LIST) = MENU; M32(MANAGER + 0xFC) = 11; M32(MANAGER + 0x100) = 22;
    M32(MENU) = mode == WRONG_TABLE ? VT : MENU_TABLE;
    M32(VT + 0x14) = M32(MENU_TABLE + 0x14) = mode == WRONG_CALLBACK ? OTHER_TICK : 0x885980;
    M32(MENU + 8) = MOVIE; M32(MOVIE + 0x30) = VIEW; M32(VIEW) = VT; M32(VT + 0x70) = GET_ENV;
    M32(ENV + 8) = M32(ENV + 12) = VM_STACK; M32(ENV + 16) = VM_STACK + 0x400;
    M32(MOVIE + 0x23B8) = STRINGS; M32(STRINGS + 12) = 1; M32(STRINGS + 8) = STRINGS + 0x80;
    M32(STRINGS + 0x80) = STRING; M32(STRING + 8) = 3; M32(STRING) = RESULT; /* valid EAX, AL = 0 */
    M8(MENU + 0x10) = mode == HIDDEN ? 0 : 0x40; M32(MENU + 0xF4) = 1;
    M8(MENU + 0xFF) = mode == RACE_BUSY; M8(MENU + 0x100) = mode == SEX_BUSY;
    M32(MENU + 0xCC) = ROW; M32(MENU + 0xD4) = 1; M32(MENU + 0xE4) = 0;
    M32(ROW + 4) = TABLE; M32(ROW + 12) = 2; M8(ROW + 16) = mode != UNINITIALIZED;
    M32(0x1B18B94) = M32(NOSE + 0x18) = LABEL; M32(TABLE + 0x18) = mode == DUPLICATE ? LABEL : LABEL + 8;
    M32(NOSE + 0x14) = 2; M32(NOSE + 0x120) = 1; MF32(NOSE) = -1; MF32(NOSE + 4) = 1;
    MF32(NOSE + 0x12C) = 0.25f; MF32(TABLE + 0x12C) = 0.5f;
    if (mode >= FACE) {
        M32(TABLE + 0x14) = 2; M32(TABLE + 0x120) = 0; MF32(TABLE + 4) = 1;
    }
    M32(TABLE + 0x10) = M32(TABLE + 0x124) = UINT32_MAX; MF64(0x108E948) = 4294967296.0;
    M32(0x1B2E8E4) = PLAYER; M32(PLAYER + 0x24) = BASE; M32(BASE) = 0x10A5964;
    M32(0x10A598C) = 0x55B970; M32(BASE + 0xC) = 7; M8(BASE + 0x24) = 1;
    M32(0x1B2E38C) = SAVES; M32(SAVES + 0x3E8) = CHANGES; M8(DATA + 0x334) = mode == SUPPRESSED;
    M32(PLAYER) = VT; M32(VT + 0x1FC) = GET_NULL; M32(PLAYER + 0x20) = SUB; M32(SUB + 8) = NO_SCENE;
    M32(0x1B38308) = M32(PLAYER + 0x88) = MANAGER;
    M32(0x1B40E3C) = HEAP; M32(HEAP) = VT; M32(VT + 0x30) = FREE_ARRAY; M32(0x10E395C) = 0x844270;
    M32(0x1B3FD38) = mode == UNREADY; M32(0x1B3FD30) = LIST + 4;
    M32(LIST + 4) = SCENE; M32(SCENE + 0x10) = 0x10000000;
}

void exercise_construct(CPU *), exercise_destroy(CPU *), exercise_remove(CPU *), exercise_activate(CPU *);
void exercise_select(CPU *), exercise_race(CPU *), exercise_sex(CPU *);
static void lifecycle(void) {
    setup();
    cpu.r[1] = cpu.r[7] = cpu.r[0] = MENU;
    exercise_construct(&cpu);
    exercise_remove(&cpu);
    assert(resets == 2 && !(M32(MENU + 0x10) & 0x40));
    exercise_activate(&cpu);
    assert(resets == 3 && (M32(MENU + 0x10) & 0x40));
    cpu.r[6] = MENU; cpu.r[7] = 2;
    exercise_select(&cpu);
    assert(resets == 4 && M32(MENU + 0xE4) == 2);
    cpu.r[7] = 4;
    exercise_race(&cpu);
    assert(resets == 5 && M32(MENU + 0xE4) == 4);
    cpu.r[6] = 0; cpu.r[7] = MENU;
    exercise_sex(&cpu);
    assert(resets == 6 && !M32(MENU + 0xF4));
    exercise_destroy(&cpu);
    exercise_construct(&cpu); /* reused address */
    assert(resets == 8);
    M32(MENU) = VT;
    exercise_remove(&cpu);
    exercise_activate(&cpu);
    assert(resets == 8);
    skyrim_ece_nose_commit_selected = false;
    exercise_destroy(&cpu);
    assert(resets == 8);
}

int main(void) {
    MEM = calloc(1, GUEST_TEB_BASE + 0x1000); assert(MEM);
    lifecycle();
    for (mode = 0; mode < CASES; ++mode) {
        setup();
        f_A5CD90(&cpu);
        bool success = mode == ACCEPT || mode == SYNC || mode == ZERO_VALUE;
        assert(cpu.r[4] == STACK + 4 && !M32(DATA + 0x4AC) && returned == 1);
        if (mode >= FACE) {
            assert(ticks == 1 && edits == (unsigned)(mode != FACE_BAD_FIELD));
            assert(failures == (unsigned)(mode != FACE));
            assert((mode == FACE) == (frees == 1 && published == 1 && marks == 1 &&
                                     changes == 1 && updates == 1 && end == 1));
            if (mode != FACE) assert(!frees && !published && !marks && !changes && !updates && !end);
            continue;
        }
        assert(ticks == (unsigned)(mode == ACCEPT || mode >= RACE_BUSY));
        assert(edits == (unsigned)(mode == ACCEPT || mode >= REFUSED));
        assert(failures == (unsigned)(mode >= UNREADY && !success && mode != REFUSED));
        assert(frees == (unsigned)(mode == ACCEPT || mode >= BAD_PACKET));
        assert(published == (unsigned)(mode == ACCEPT || mode >= UI_FAILURE));
        assert(marks == (unsigned)(mode == ACCEPT || mode >= SUPPRESSED));
        assert(changes == (unsigned)(success || mode == NO_MODEL));
        assert(updates == (unsigned)(success || mode == SUPPRESSED));
        assert(end == (unsigned)success && resets == (unsigned)(mode == RESET));
    }
    /* The retained publisher indexes +0xc0 for male and +0xcc for female.
     * Leave the inactive array empty so the wrong offset cannot pass. */
    mode = FACE;
    setup();
    M32(MENU+0xf4) = 0; M8(BASE+0x24) = 0;
    M32(MENU+0xc0) = ROW; M32(MENU+0xc8) = 1;
    M32(MENU+0xcc) = 0; M32(MENU+0xd4) = 0;
    f_A5CD90(&cpu);
    assert(!failures && published == 1 && marks == 1 && changes == 1 && updates == 1 && end == 1);
    free(MEM); return 0;
}
