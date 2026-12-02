/* SPDX-License-Identifier: GPL-3.0-only
 * Private staging input. Compiled once, inside Classic's retained dispatcher.
 * Tick supplies a host-validated live receiver and readable descriptors. No
 * address from this operation survives its return. Never drive a race rebuild
 * or borrow its return PC for the setter, UI publication or change marker. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

enum { ECE_ROW_BYTES = 0x134, ECE_MAX_ROWS = 256 };
typedef struct {
    CPU *owner;
    uint32_t menu, rows, row, view;
    SkyrimEceCommit op;
    uint8_t *expected;
    bool interrupted;
} EceDispatch;

static _Thread_local EceDispatch *ece_dispatching;

void skyrim_ece_commit_reset(CPU *c, uint32_t menu) {
    if (ece_dispatching) ece_dispatching->interrupted = true;
    skyrim_ece_nose_commit_notify(c, SkyrimEceCommitReset, menu, NULL);
}

static bool ece_range(uint32_t at, uint32_t size) {
    return at >= 0x10000 && !(at & 3u) && (uint64_t)at + size <= GUEST_VA_END;
}

static bool ece_same(const EceDispatch *d) {
    const SkyrimEceCommit *op = &d->op;
    const uint32_t m = d->menu;
    if (d->interrupted || TL32(m) != 0x10E7404 || !(TL8(m + 0x10) & 0x40) ||
        TL8(m + 0xFF) || TL8(m + 0x100) || TL32(m + 0xF4) != 1 ||
        TL32(m + 8) != op->movie || TL32(op->movie + 0x30) != d->view || !d->view ||
        TL32(0x1B2E8E4) != op->actor || TL32(op->actor + 0x24) != op->base ||
        TL32(op->base) != 0x10A5964 || TL32(0x10A598C) != 0x55B970 ||
        TL32(m + 0xCC) != d->rows || TL32(m + 0xE4) != d->row || TL32(m + 0xD4) <= d->row)
        return false;
    uint32_t race_row = d->rows + 20 * d->row;
    return TL8(race_row + 0x10) == 1 && TL32(race_row + 4) == op->table &&
           TL32(race_row + 12) == op->count &&
           !memcmp(MEM + op->table, d->expected, op->count * ECE_ROW_BYTES);
}

static bool ece_current(EceDispatch *d) {
    SkyrimEceCommit op = d->op;
    return !d->interrupted && skyrim_ece_nose_commit_notify(d->owner, SkyrimEceCommitCurrent, d->menu, &op)
        && ece_same(d);
}

static bool ece_number(uint32_t at, double value) {
    return !TL32(at) && TL32(at + 4) == 3 && !memcmp(MEM + at + 8, &value, sizeof value);
}

static bool ece_string(uint32_t at, uint32_t value) {
    return !TL32(at) && TL32(at + 4) == 4 && TL32(at + 8) == value;
}

/* Check the actual array that f_A63C40 will pass through f_844270 to
 * UI.call. No managed or uninitialized argument is accepted. The unused
 * upper word of a 32-bit string pointer need not be initialized by GFx. */
static bool ece_packet(const EceDispatch *d, uint32_t array) {
    const uint32_t length = 1 + 8 * d->op.count;
    const uint32_t data = TL32(array + 4);
    if (!ece_same(d) || TL32(array) != 0x10E3958 || TL32(0x10E395C) != 0x844270 ||
        TL32(array + 8) != length || TL32(array + 12) < length ||
        !ece_range(data, length * 16) || TL32(data) || TL32(data + 4) != 1) return false;
    for (unsigned i = 0; i < d->op.count; ++i) {
        const uint32_t a = data + 16 + i * 128, row = d->op.table + i * ECE_ROW_BYTES;
        if (!ece_string(a, TL32(row + 0x18)) || !ece_number(a + 16, (int32_t)TL32(row + 0x10)) ||
            !ece_string(a + 32, row + 0x1C) || !ece_number(a + 48, MF32(row)) ||
            !ece_number(a + 64, MF32(row + 4)) || !ece_number(a + 80, MF32(row + 0x12C)) ||
            !ece_number(a + 96, MF32(row + 0xC)) || !ece_number(a + 112, TL32(row + 0x124)))
            return false;
    }
    return true;
}

/* These two functions are derived from the pinned original guest bodies. */
static bool ece_publish(CPU *c, EceDispatch *d);
static bool ece_finish(CPU *c, EceDispatch *d);

/* Before dispatch, the host verifies the CPU and its real stack mapping,
 * the active race and full descriptor table, and both bounded strings of
 * every slider. Recheck shape, finiteness and the unique nose descriptor. */
static bool ece_begin(EceDispatch *d) {
    const SkyrimEceCommit *op = &d->op;
    const uint32_t menu = d->menu, sp = d->owner->r[4];
    const uintptr_t slot = (uintptr_t)d->owner->thread;
    if (!op->ticket || d->interrupted || slot >= GUEST_STACK_SLOTS ||
        d->owner->fs_base != GUEST_TEB_BASE + 0x2000 * slot || (sp & 3) ||
        sp < GUEST_STACK_BASE + GUEST_STACK_SIZE * slot + 0x10000 ||
        sp > GUEST_STACK_BASE + GUEST_STACK_SIZE * (slot + 1) ||
        !op->count || op->count > ECE_MAX_ROWS || op->index >= op->count ||
        !ece_range(op->actor, 0x28) || !ece_range(op->base, 4) || !ece_range(op->movie, 0x34) ||
        !ece_range(op->table, op->count * ECE_ROW_BYTES) || TL32(0x10E395C) != 0x844270)
        return false;
    d->rows = TL32(menu + 0xCC);
    d->row = TL32(menu + 0xE4);
    if (!ece_range(d->rows, 20) || (uint64_t)d->rows + 20ull * d->row + 20 > GUEST_VA_END)
        return false;
    d->view = TL32(op->movie + 0x30);
    const uint32_t label = TL32(0x1B18B94);
    if (!label || !(d->expected = malloc(op->count * ECE_ROW_BYTES))) return false;
    memcpy(d->expected, MEM + op->table, op->count * ECE_ROW_BYTES);
    if (!ece_same(d)) return false;
    for (unsigned i = 0; i < op->count; ++i) {
        const uint32_t row = op->table + i * ECE_ROW_BYTES;
        if (!isfinite(MF32(row)) || !isfinite(MF32(row + 4)) ||
            !isfinite(MF32(row + 0xC)) || !isfinite(MF32(row + 0x12C)) ||
            !TL32(row + 0x18) || !memchr(MEM + row + 0x1C, 0, 0x104) ||
            (TL32(row + 0x18) == label) != (i == op->index)) return false;
        if (i == op->index && (TL32(row + 0x14) != 2 || TL32(row + 0x120) != 1))
            return false;
    }
    return true;
}

static bool ece_event(EceDispatch *d, enum SkyrimEceCommitEvent what) {
    SkyrimEceCommit op = d->op;
    return skyrim_ece_nose_commit_notify(d->owner, what, d->menu, &op);
}

/* The original caller still owns the menu. Its next action, including
 * both argument pushes, resumes unmodified. Never trigger a dirty rebuild.
 * All host notices see this same CPU, frame and ticket. */
static void ece_retained(CPU *c, uint32_t menu) {
    if (ece_dispatching) { ece_dispatching->interrupted = true; return; }
    const CPU saved = *c;
    const uint32_t sp = c->r[4];
    const bool idle = !(TL8(menu + 0xFF) || TL8(menu + 0x100));
    EceDispatch d = {.owner = c, .menu = menu};
    ece_dispatching = &d;
    if (!skyrim_ece_nose_commit_notify(c, SkyrimEceCommitTick, menu, idle ? &d.op : NULL) || !idle)
        goto out;
    if (!ece_begin(&d)) goto fail;
    c->r[1] = menu;
    M32(c->r[4] = sp - 4) = 0;
    f_87EAA0(c);
    bool ready = c->r[4] == sp && (uint8_t)c->r[0];
    *c = saved;
    if (!ready || !ece_same(&d)) goto fail;

    SkyrimEceCommit chosen = d.op;
    if (!skyrim_ece_nose_commit_notify(c, SkyrimEceCommitDispatch, menu, &chosen))
        goto out; /* The editor already reported its terminal result. */
    d.op.bits = chosen.bits;
    memcpy(d.expected + ECE_ROW_BYTES * d.op.index + 0x12C, &chosen.bits, 4);
    if (!ece_current(&d)) goto fail;

    c->r[1] = menu;
    c->r[4] = sp - 12;
    M32(sp - 12) = M32(sp - 8) = M32(sp - 4) = 0;
    bool ui = ece_publish(c, &d) && c->r[4] == sp;
    *c = saved;
    if (!ui || !ece_current(&d) || !ece_event(&d, SkyrimEceCommitUI) || !ece_current(&d)) goto fail;

    c->r[1] = menu;
    M32(c->r[4] = sp - 4) = 0;
    bool marked = ece_finish(c, &d) && c->r[4] == sp;
    *c = saved;
    if (!marked || !ece_current(&d) || !ece_event(&d, SkyrimEceCommitMark) ||
        !ece_event(&d, SkyrimEceCommitActor) || !ece_current(&d) || !ece_event(&d, SkyrimEceCommitEnd))
        goto fail;
    goto out;
fail:
    *c = saved;
    ece_event(&d, SkyrimEceCommitFailed);
out:
    *c = saved;
    free(d.expected);
    ece_dispatching = NULL;
}
