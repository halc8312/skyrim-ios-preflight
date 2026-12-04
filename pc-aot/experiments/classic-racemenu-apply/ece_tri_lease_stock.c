/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_tri_lease_stock.h"
#include "rt.h"
#include <string.h>

enum {
    SERVICE_SLOT = 0x1B1A494, SERVICE = 0x1B1A4A0, SERVICE_TABLE = 0x10BE510,
    TRI_TABLE = 0x10BE9D4, DELETE_THIS = 0xAB5360, LOOKUP = 0x5A2B40, ASSIGN = 0x5A08B0
};

typedef struct { uint32_t entry, tri; } Held;

static _Thread_local struct {
    CPU *cpu;
    const uint8_t *memory;
    EceNoseRead read;
    void *context;
    uint32_t sp, teb, tid;
    Held held[ECE_HEAD_PART_LIMIT];
    unsigned count;
    bool busy, failed;
} scope;

static bool word(uint32_t addr, unsigned off, uint32_t *out) {
    return addr >= 0x10000 && !(addr & 3) && (uint64_t)addr + off + 4 <= GUEST_VA_END &&
           scope.read(scope.context, addr + off, out, 4);
}

static bool same(uint32_t addr, unsigned off, uint32_t expected) {
    uint32_t n;
    return word(addr, off, &n) && n == expected;
}

static bool shim(uint32_t slot, const char *name) {
    uint32_t target;
    return word(slot, 0, &target) && target >= GUEST_THUNK_BASE &&
           target == rt_import_opt("kernel32.dll", name);
}

static bool owner(CPU *c) {
    if (!MEM || MEM != scope.memory || !c || c != scope.cpu || rt_current_cpu() != c || c->fs_base != scope.teb ||
        (c->r[4] & 3) || c->r[4] != scope.sp) return false;
    uintptr_t slot = (uintptr_t)c->thread;
    if (slot >= GUEST_STACK_SLOTS || scope.teb != GUEST_TEB_BASE + slot * 0x2000) return false;
    uint32_t low = GUEST_STACK_BASE + (uint32_t)slot * GUEST_STACK_SIZE, high, scratch;
    return same(scope.teb, 0x18, scope.teb) && scope.tid && same(scope.teb, 0x24, scope.tid) &&
           same(scope.teb, 8, low) && word(scope.teb, 4, &high) && high <= low + GUEST_STACK_SIZE &&
           scope.sp >= low + 0x10000 && scope.sp <= high &&
           word(scope.sp - 4, 0, &scratch) && word(scope.sp - 0x140, 0, &scratch) &&
           shim(0x106B150, "InterlockedIncrement") && shim(0x106B154, "InterlockedDecrement") &&
           same(TRI_TABLE, 4, DELETE_THIS);
}

/* f_5A03C0 publishes this singleton. Do not initialize it from the
 * inspection path. The live menu must have initialized it already. */
static bool service(void) {
    return same(SERVICE_SLOT, 0, SERVICE) && same(SERVICE, 0, SERVICE_TABLE);
}

/* Only the released ordinary CharGen files. Path recognition does not
 * establish provenance; the host authenticates the loaded resource. */
static bool reviewed_path(uint32_t address, uint16_t vertices) {
    static const struct { const char *name; uint16_t vertices; } files[] = {
        {"femaleheadchargen.tri", 996}, {"eyesfemalechargen.tri", 176},
        {"mouth/mouthhumanfchargen.tri", 141}, {"faceparts/femaleheadbrowschargen.tri", 102},
        {"faceparts/femaleheadmaskleftsidechargen.tri", 150}, {"faceparts/femaleheadmaskrightsidechargen.tri", 151},
#define ECE_EXTRA_PART(key, dir, file, path, size, sha, n, records, up, down, minus, plus) {path, n},
#include "../../ios/runtime-port/ece_part_identities.h"
#undef ECE_EXTRA_PART
    };
    static const char prefix[] = "actors/character/character assets/";
    char text[128];
    if (address < GUEST_HEAP_BASE || address > GUEST_VA_END - sizeof text) return false;
    for (unsigned i = 0; i < sizeof text; ++i) {
        uint8_t ch;
        if (!scope.read(scope.context, address + i, &ch, 1)) return false;
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        text[i] = ch == '\\' ? '/' : (char)ch;
        if (ch) continue;
        const char *relative = text + (!strncmp(text, "meshes/", 7) ? 7 : 0);
        if (strncmp(relative, prefix, sizeof prefix - 1)) return false;
        for (unsigned j = 0; j < sizeof files / sizeof *files; ++j)
            if (vertices == files[j].vertices && !strcmp(relative + sizeof prefix - 1, files[j].name))
                return true;
        return false;
    }
    return false;
}

static bool live(Held h) {
    uint32_t refs;
    if (h.entry < GUEST_HEAP_BASE || !word(h.entry, 0, &refs) || !refs || refs >= INT32_MAX ||
        !same(h.entry, 0x2C, h.tri)) return false;
    for (unsigned i = 0; i < scope.count; ++i) {
        if (scope.held[i].entry == h.entry) {
            if (!refs || scope.held[i].tri != h.tri) return false;
            --refs;
        }
    }
    /* A null TRI is never selectable, but its original entry can be dropped. */
    return !h.tri || (h.tri >= GUEST_HEAP_BASE && same(h.tri, 0, TRI_TABLE) &&
                      word(h.tri, 4, &refs) && refs && refs < INT32_MAX);
}

bool ece_tri_stock_begin(CPU *c, EceNoseRead read, void *context) {
    if (scope.cpu) { scope.failed = true; return false; }
    if (!c || !read || rt_current_cpu() != c) return false;
    scope.cpu = c;
    scope.memory = MEM;
    scope.teb = c->fs_base;
    scope.sp = c->r[4];
    scope.read = read;
    scope.context = context;
    scope.busy = true;
    if (!word(scope.teb, 0x24, &scope.tid) || !owner(c) || !service() || scope.failed) {
        memset(&scope, 0, sizeof scope);
        return false;
    }
    scope.busy = false;
    return true;
}

bool ece_tri_stock_current(CPU *c) {
    if (!scope.cpu || scope.failed) return false;
    if (scope.busy) { scope.failed = true; return false; }
    scope.busy = true;
    if (!owner(c) || !service()) scope.failed = true;
    for (unsigned i = 0; i < scope.count && !scope.failed; ++i)
        if (!scope.held[i].tri || !live(scope.held[i])) scope.failed = true;
    scope.busy = false;
    return !scope.failed;
}

uint32_t ece_tri_stock_lookup(CPU *c, uint32_t path, uint16_t vertices) {
    if (!ece_tri_stock_current(c)) return 0;
    scope.busy = true;
    if (scope.count == ECE_HEAD_PART_LIMIT || !reviewed_path(path, vertices) || scope.failed) {
        scope.failed = true;
        scope.busy = false;
        return 0;
    }
    /* Just the three arguments of the stock lookup. No geometry pointer
     * or persistent guest scratch allocation is passed into the service. */
    const CPU saved = *c;
    const uint32_t slot = c->r[4] - 12, args[] = {path, slot, slot + 4};
    c->r[4] = slot;
    M32(slot) = M32(slot + 8) = 0;
    M32(slot + 4) = vertices;
    uint32_t status = rt_invoke(c, LOOKUP, 3, args);
    Held h = {.entry = M32(slot)};
    M32(slot) = 0; /* Move, without duplicating the stock caller reference. */
    *c = saved;
    if (h.entry) {
        if (!word(h.entry, 0x2C, &h.tri)) scope.failed = true;
        scope.held[scope.count++] = h;
    }
    if (status || !h.tri || !live(h)) scope.failed = true;
    scope.busy = false;
    return scope.failed ? 0 : h.entry;
}

bool ece_tri_stock_release(CPU *c, uint32_t entry) {
    if (!scope.cpu) return false;
    if (scope.busy || !scope.count || scope.held[scope.count - 1].entry != entry) {
        scope.failed = true;
        return false;
    }
    scope.busy = true;
    if (!owner(c) || !live(scope.held[scope.count - 1])) {
        scope.busy = false;
        scope.failed = true;
        return false;
    }
    /* f_5A08B0 assigns an empty entry, using the stock decrement and
     * last-reference destruction/free. Consume the reference only once. */
    const CPU saved = *c;
    const uint32_t slot = c->r[4] - 8, empty = slot + 4;
    c->r[4] = c->r[1] = slot;
    M32(slot) = entry;
    M32(empty) = 0;
    uint32_t result = rt_invoke(c, ASSIGN, 1, &empty);
    bool ok = result == slot && !M32(slot);
    *c = saved;
    scope.held[--scope.count] = (Held){0};
    if (!ok) scope.failed = true;
    scope.busy = false;
    return ok;
}

bool ece_tri_stock_end(CPU *c) {
    if (!c || scope.cpu != c || scope.busy || rt_current_cpu() != c) return false;
    if (scope.count || !ece_tri_stock_current(c)) scope.failed = true;
    while (scope.count) {
        if (!ece_tri_stock_release(c, scope.held[scope.count - 1].entry)) return false;
    }
    const bool ok = !scope.failed;
    memset(&scope, 0, sizeof scope);
    return ok;
}

bool ece_tri_stock_active(void) { return scope.cpu != NULL; }
