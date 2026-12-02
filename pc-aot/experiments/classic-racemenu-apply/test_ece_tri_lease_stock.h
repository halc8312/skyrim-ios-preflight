/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the stock adapter against an authored CPU, cache and stack. */
#include "ece_tri_lease_stock.h"
#include "rt.h"
#include "funcs_exe.h"
#include "lift_prelude.h"

enum {
    STACK = GUEST_STACK_BASE + 0x20000, OPTIONS = STACK - 8,
    EMPTY = 0x60014, NAME_REF = 0x60020, SCRATCH = 0x60030, SERVICE = 0x1B1A4A0, DESTROY = 0xAB5360
};
#define INCREMENT (GUEST_THUNK_BASE + 0x10u)
#define DECREMENT (GUEST_THUNK_BASE + 0x20u)

static unsigned frees, destroys;
static bool fail_lookup;
static uint16_t expected_vertices;
static CPU owner;

CPU *rt_current_cpu(void) { return &owner; }
uint32_t rt_import_opt(const char *module, const char *name) {
    assert(!strcmp(module, "kernel32.dll"));
    if (!strcmp(name, "InterlockedIncrement")) return INCREMENT;
    assert(!strcmp(name, "InterlockedDecrement"));
    return DECREMENT;
}
void rt_call(CPU *c, uint32_t fn) {
    assert(c == &owner);
    if (fn == 0x5A2B40) f_5A2B40(c);
    else if (fn == 0x5A08B0) f_5A08B0(c);
    else abort();
}

static void stock_init(Fixture *f) {
    frees = destroys = 0;
    owner = (CPU){.r = {1, 2, 3, 4, STACK, 6, 7, 8}, .fs_base = GUEST_TEB_BASE};
    put(GUEST_TEB_BASE + 0x18, GUEST_TEB_BASE);
    put(GUEST_TEB_BASE + 0x24, 1);
    put(GUEST_TEB_BASE + 4, GUEST_STACK_BASE + GUEST_STACK_SIZE);
    put(GUEST_TEB_BASE + 8, GUEST_STACK_BASE);
    put(0x106B150, INCREMENT);
    put(0x106B154, DECREMENT);
    put(0x10BE9D4 + 4, DESTROY);
    put(0x1B1A494, SERVICE);
    put(SERVICE, 0x10BE510);
    put(EMPTY, 0);
    if (f->mode == GOOD) {
        CPU stranger = owner;
        assert(!ece_tri_stock_begin(&stranger, read_memory, f));
        owner.r[4] = GUEST_STACK_BASE + 16;
        assert(!ece_tri_stock_begin(&owner, read_memory, f));
        owner.r[4] = STACK;
        put(SERVICE, 0);
        assert(!ece_tri_stock_begin(&owner, read_memory, f));
        put(SERVICE, 0x10BE510);
        put(0x106B154, INCREMENT);
        assert(!ece_tri_stock_begin(&owner, read_memory, f));
        put(0x106B154, DECREMENT);
    }
    assert(ece_tri_stock_begin(&owner, read_memory, f));
}

void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    uint32_t sp = c->r[4], ret = read32(sp);
    if (target == DESTROY) {
        assert(ret == 0x5A0685 && read32(c->r[1] + 4) == 0);
        ++destroys;
        c->r[4] += 4;
        return;
    }
    assert((target == INCREMENT && ret == 0x5A08CC) ||
           (target == DECREMENT && (ret == 0x5A08D9 || ret == 0x5A0678)));
    uint32_t ref = read32(sp + 4);
    assert(read32(ref));
    c->r[0] = read32(ref) + (target == INCREMENT ? 1u : UINT32_MAX);
    put(ref, c->r[0]);
    c->r[4] += 8;
}

/* Resource-service and path-normalization doubles. The successful stock
 * lookup copies its holder's entry through the unmodified f_5A08B0. */
void f_A3F5C0(CPU *c) {
    assert(read32(c->r[4] + 8) == 260);
    c->r[0] = read32(c->r[4] + 12);
    c->r[4] += 4;
}
void f_A3A090(CPU *c) { c->r[0] = 1; c->r[4] += 4; }
void f_5A28B0(CPU *c) {
    uint32_t sp = c->r[4], path = read32(sp + 4), out = read32(sp + 8), options = read32(sp + 20);
    assert(c->r[1] == SERVICE && read32(sp) == 0x5A2BB5 && !read32(out));
    assert(options == OPTIONS && read32(options) == expected_vertices && !read32(options + 4));
    if (!fail_lookup) put(out, path - PATH + HOLDER);
    c->r[0] = fail_lookup ? 1 : 0;
    c->r[4] += 24;
}
void f_6483F0(CPU *c) { assert(c->r[1] == SERVICE + 0x68); c->r[4] += 8; }
void f_5A1970(CPU *c) { (void)c; abort(); }
void f_5A1AC0(CPU *c) { (void)c; abort(); }

void f_5A04B0(CPU *c) { assert(!read32(c->r[1] - 8 + 0x2C)); c->r[4] += 4; }
void f_A51C20(CPU *c) { c->r[4] += 4; }
void f_A487B0(CPU *c) {
    uint32_t entry = read32(c->r[4] + 4);
    assert(read32(c->r[4]) == 0x5A08F1 && !read32(entry) && !read32(entry + 0x2C));
    ++frees;
    c->r[4] += 12;
}
void f_A4BC20(CPU *c) { c->r[4] += 4; }
void f_A4C220(CPU *c) { c->r[4] += 4; }
void f_5A7120(CPU *c) { (void)c; abort(); }
void f_5A7170(CPU *c) { (void)c; abort(); }

static uint32_t stock_lookup(uint32_t path, uint16_t vertices, bool fail) {
    CPU saved = owner;
    fail_lookup = fail;
    expected_vertices = vertices;
    const uint32_t entry = ece_tri_stock_lookup(&owner, path, vertices);
    assert(!memcmp(&owner, &saved, sizeof owner));
    return entry;
}

static void clear_slot(uint32_t slot) {
    CPU c = {0};
    c.r[1] = slot;
    c.r[4] = STACK;
    put(STACK + 4, EMPTY);
    f_5A08B0(&c);
    assert(c.r[4] == STACK + 8 && c.r[0] == slot && !read32(slot));
}

static void stock_release(uint32_t entry) {
    CPU saved = owner;
    assert(ece_tri_stock_release(&owner, entry));
    assert(!memcmp(&owner, &saved, sizeof owner));
}
static void stock_drop_cache(unsigned i) { clear_slot(at(i, HOLDER + 0x1C)); }

static void stock_names(const EceTriLease *l, uint32_t name, uint32_t expected) {
    assert(ece_tri_stock_current(&owner));
    CPU c = {0};
    put(NAME_REF, name);
    put(STACK + 4, SCRATCH);
    put(STACK + 8, NAME_REF);
    c.r[4] = STACK;
    c.r[1] = l->tri;
    f_5A7570(&c);
    assert(c.r[4] == STACK + 12 && c.r[0] == expected);
    if (expected) return;
    /* Only the innermost stock routine is exercised on proven absence.
     * Both deformation callees abort. Outer FaceGen routines can change
     * geometry flags or caches even when this name is missing. */
    put(STACK + 4, NAME_REF);
    put(STACK + 8, l->part.geometry);
    put(STACK + 12, 0x3F000000);
    put(STACK + 16, 1);
    c.r[4] = STACK;
    c.r[1] = l->tri;
    f_5A75F0(&c);
    assert(c.r[4] == STACK + 20 && !(c.r[0] & 0xFF));
}

static void stock_done(Fixture *f) {
    unsigned last = f->mode == DROP_CACHE ? PARTS : 0;
    assert(frees == last && destroys == last);
    assert(ece_tri_stock_end(&owner) == (f->mode != FAILED_LOOKUP));
    assert(!ece_tri_stock_current(&owner));
    if (f->mode != GOOD) return;
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    assert(!stock_lookup(at(HEAD, PATH), 995, false));
    assert(!ece_tri_stock_end(&owner) && read32(at(HEAD, ENTRY)) == 1);
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    MEM[at(HEAD, PATH)] = 'X'; /* Same vertices, wrong requested resource. */
    assert(!stock_lookup(at(HEAD, PATH), 996, false));
    MEM[at(HEAD, PATH)] = 'A';
    assert(!ece_tri_stock_end(&owner) && read32(at(HEAD, ENTRY)) == 1);
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    assert(stock_lookup(at(HEAD, PATH), 996, false) == at(HEAD, ENTRY));
    assert(stock_lookup(at(HEAD, PATH), 996, false) == at(HEAD, ENTRY));
    assert(read32(at(HEAD, ENTRY)) == 3);
    stock_release(at(HEAD, ENTRY));
    stock_release(at(HEAD, ENTRY));
    assert(ece_tri_stock_end(&owner) && read32(at(HEAD, ENTRY)) == 1);
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    assert(stock_lookup(at(HEAD, PATH), 996, false) == at(HEAD, ENTRY));
    assert(!ece_tri_stock_release(&owner, at(BROWS, ENTRY)));
    assert(!ece_tri_stock_end(&owner) && read32(at(HEAD, ENTRY)) == 1);
    assert(read32(at(BROWS, ENTRY)) == 1);
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    const uint32_t entry = stock_lookup(at(HEAD, PATH), 996, false);
    assert(entry && read32(entry) == 2);
    owner.r[4] -= 4;
    assert(!ece_tri_stock_release(&owner, entry) && !ece_tri_stock_end(&owner));
    assert(read32(entry) == 2);
    owner.r[4] += 4;
    assert(!ece_tri_stock_end(&owner) && read32(entry) == 1);
    assert(!ece_tri_stock_release(&owner, entry));
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    assert(stock_lookup(at(HEAD, PATH), 996, false) == entry);
    put(entry + 0x2C, at(BROWS, TRI));
    assert(!ece_tri_stock_current(&owner) && !ece_tri_stock_end(&owner));
    assert(read32(entry) == 2);
    put(entry + 0x2C, at(HEAD, TRI));
    assert(!ece_tri_stock_end(&owner) && read32(entry) == 1);
    assert(ece_tri_stock_begin(&owner, read_memory, f));
    assert(ece_tri_stock_end(&owner));
}
