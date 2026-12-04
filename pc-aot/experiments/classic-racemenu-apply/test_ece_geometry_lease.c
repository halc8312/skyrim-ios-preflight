/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_geometry_lease.h"
#include "rt.h"
#include "lift_prelude.h"

#include <assert.h>
#include <string.h>
#include <errno.h>
#include "mod_ece_head_mesh.h"
extern int ece_geometry_export_head(CPU *,uint32_t,uint32_t,uint32_t,unsigned,EceNoseRead,void *,EceHeadExportMesh *);

enum {
    H = GUEST_HEAP_BASE, LIMIT = H + 0x20000, TEB = GUEST_TEB_BASE,
    STACK = GUEST_STACK_BASE + 0x18000, TID = 71, TLS = H + 0x10000,
    FACE = H + 0x1000, CHILDREN = H + 0x2000, LIST = H + 0x3000,
    BUCKETS = H + 0x4000, RENDERER = H + 0x4500, MORPH_NAME = H + 0x4800,
    MANAGER = 0x1b37a20, TABLE = MANAGER + 0x14, SENTINEL = 0x125d418,
    EXTRA_LOCK = 0x1b9128c, KEY_SLOT = 0x1b1df24, FOD = H + 0x4904,
    INCREMENT = GUEST_THUNK_BASE + 4, DECREMENT = INCREMENT + 4, CAS = DECREMENT + 4,
    THREAD_ID = CAS + 4, WAIT = THREAD_ID + 4, TICK = WAIT + 4
};
#define PART(i)     (H + 0x5000 + (i) * 0x1000)
#define PATH(i)     (PART(i) + 0x104)
#define TRI_PATH(i) (PART(i) + 0x124)
#define NAME(i)     (PART(i) + 0x144)
#define SHAPE(i)    (PART(i) + 0x200)
#define DATA(i)     (PART(2-(i)) + 0x400)
#define POS(i)      (PART(i) + 0x500)
#define ENTRY(i)    (PART(i) + 0x600)
#define MODEL(i)    (PART(i) + 0x700)
#define PAYLOAD(i)  (PART(i) + 0x800)
#define TRI(i)      (PART(i) + 0x900)
#define RESOURCE(i) (PART(i) + 0xa00)
#define EXTRAS(i)   (PART(i) + 0xb00)
#define EXTRA(i)    (PART(i) + 0xc00)
#define OUTPUT(i)   (PART(i) + 0xd00)
#define OTHER(i)    (PART(i) + 0xe00)

uint8_t *MEM;
static CPU cpu, *current = &cpu;
static EceGeometryLease lease;
static unsigned visitor, interns, ticks, deleted, held, locked, tries;
static uint32_t refs[32], locks[4], hashes[3], deny;
static uint32_t constructing;
static bool fail_second, exporting;
static const char *const shims[] = {
    "InterlockedIncrement", "InterlockedDecrement", "InterlockedCompareExchange",
    "GetCurrentThreadId", "Sleep", "GetTickCount"
};

CPU *rt_current_cpu(void) { return current; }

uint32_t rt_import_opt(const char *dll, const char *name) {
    assert(!strcmp(dll, "kernel32.dll"));
    for (unsigned i = 0; i < sizeof shims / sizeof *shims; ++i)
        if (!strcmp(name, shims[i])) return INCREMENT + i * 4;
    abort();
}

/* Fixed destinations only. The stock guest code decides which methods
 * fire, which references change, and whether DeleteThis is reached. */
void f_4B7A20(CPU *), f_AB5360(CPU *), f_5A4790(CPU *), f_A4A570(CPU *);
void f_A4AFC0(CPU *), f_A4B0F0(CPU *), f_A4B040(CPU *), f_A4B100(CPU *);
void f_5A4070(CPU *), f_AC1010(CPU *), f_AC1070(CPU *), f_AC10B0(CPU *);
void f_AAE1D0(CPU *), f_AAF450(CPU *), f_C707B0(CPU *), f_4F8CA0(CPU *);
void f_AB45F0(CPU *), f_5A73A0(CPU *), f_5A7650(CPU *);

void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    switch (target) {
        case THREAD_ID: RET(TID, 0);
        case INCREMENT: RET(++M32(ARG(0)), 1);
        case DECREMENT: RET(--M32(ARG(0)), 1);
        case CAS: {
            uint32_t address = ARG(0), was = M32(address);
            if (was == ARG(2)) M32(address) = ARG(1);
            RET(was, 3);
        }
        case TICK: assert(!locked); RET(++ticks, 0);
        case 0xaae1d0: f_AAE1D0(c); return;
        case 0xaaf450: f_AAF450(c); return;
        case 0xc707b0: f_C707B0(c); return;
        case 0x4f8ca0: f_4F8CA0(c); return;
        case 0xab5360: f_AB5360(c); return;
        case 0xac34d0:
            assert(c->r[1] == DATA(1) && !M32(DATA(1) + 4) && ARG(0) == 1);
            ++deleted;
            RET(0, 1);
        default: abort(); /* Includes any attempt to sleep. */
    }
}

uint32_t rt_invoke(CPU *c, uint32_t target, int count, const uint32_t *args) {
    assert(c == current);
    uint32_t self = c->r[1], sp = c->r[4];
    for (int i = count; i; --i) { c->r[4] -= 4; M32(c->r[4]) = args[i - 1]; }
    c->r[4] -= 4;
    M32(c->r[4]) = 0xfeedf00d;
    switch (target) {
        case 0x4b7a20:
            assert(count == 1 && !locked && self == sp);
            if (args[0]) {
                assert(!M32(self) && held < sizeof refs / sizeof *refs);
                refs[held++] = args[0];
            } else {
                assert(held && refs[--held] == M32(self));
            }
            f_4B7A20(c);
            assert(c->r[0] == self && M32(self) == args[0]);
            break;
        case 0xa4afc0:
            assert(!locked && (self == MANAGER + 0x30 || self == EXTRA_LOCK));
            f_A4AFC0(c);
            break;
        case 0xa4b0f0:
            assert(!locked && (self == MANAGER + 0x30 || self == EXTRA_LOCK));
            f_A4B0F0(c);
            break;
        case 0xa4b040: {
            ++tries;
            assert(locked < (exporting ? 3u : 2u) && self == DATA((exporting ? 2u : 1u) - locked) + 0x30);
            bool busy = fail_second && locked == 1;
            if (busy) M32(self) = 1; /* Competing reader arrived after probe. */
            f_A4B040(c);
            assert((uint8_t)c->r[0] == !busy);
            if (busy) M32(self) = 0;
            else locks[locked++] = self;
            break;
        }
        case 0xa4b100:
            assert(locked && self == locks[--locked]);
            f_A4B100(c);
            assert(!M32(self) && !M32(self + 4));
            break;
        case 0x5a4790: f_5A4790(c); break;
        case 0xa4a570: f_A4A570(c); c->r[4] += 8; break; /* cdecl */
        case 0x5a4070: assert(!locked); f_5A4070(c); break;
        case 0xac1010: f_AC1010(c); break;
        case 0xac1070: f_AC1070(c); break;
        case 0xac10b0: f_AC10B0(c); break;
        case 0xab45f0: assert(!locked); f_AB45F0(c); break;
        case 0x5a73a0: f_5A73A0(c); break;
        case 0x5a7650: f_5A7650(c); break;
        default: abort();
    }
    assert(c->r[4] == sp);
    return c->r[0];
}

static uint32_t call(uint32_t address, uint32_t self, int n, const uint32_t *args) {
    CPU saved = cpu;
    cpu.r[1] = self;
    uint32_t result = rt_invoke(&cpu, address, n, args);
    cpu = saved;
    return result;
}

/* Authored resource, fixed-string and final morph boundaries. No file is
 * opened and no original vertex or game state is used by this fixture. */
void f_A511C0(CPU *c) {
    assert(!locked);
    ++interns;
    M32(c->r[1]) = ARG(0);
    RET(c->r[1], 1);
}
void f_A511B0(CPU *c) { RET(0, 0); }

/* 5A7650 is the original constructor. Observe its allocation and the
 * appended vertex copy at the allocator and memcpy boundaries. */
void f_AC28E0(CPU *c) {
    assert(constructing && ARG(0) == KEY_SLOT);
    M32(c->r[1] + 8) = M32(KEY_SLOT);
    RET(c->r[1], 1);
}
void f_A48D60(CPU *c) {
    assert(constructing && c->r[1] == 0x1b418b0 && ARG(0) == 3 * 12 && !ARG(1) && !ARG(2));
    RET(constructing, 3);
}
void f_F52E30(CPU *c) {
    assert(constructing && ARG(0) == constructing + 2 * 12 && ARG(2) == 12);
    memcpy(MEM + ARG(0), MEM + ARG(1), ARG(2));
    RETC(ARG(0));
}
void f_A4BC20(CPU *c) { assert(constructing); RET(c->r[1], 0); }
void f_A4C220(CPU *c) { assert(constructing); RET(0, 0); }

void f_5A2B40(CPU *c) {
    unsigned i = visitor;
    assert(!locked && i < 2 && ARG(0) == TRI_PATH(i));
    assert(M32(SHAPE(i) + 4) == 3 && M32(MODEL(i) + 4) == 3 && M32(ENTRY(i) + 4) == 2);
    assert(!M32(MANAGER + 0x30) && !M32(ARG(1)));
    M32(ARG(1)) = RESOURCE(i);
    ++M32(RESOURCE(i));
    RETC(0);
}

void f_5A75F0(CPU *c) {
    unsigned i = visitor++;
    assert(i < 2 && c->r[1] == TRI(i) && ARG(0) == MORPH_NAME && ARG(1) == SHAPE(i));
    assert(ARG(2) == 0x3f000000 && ARG(3) == 1);
    assert(M32(DATA(i) + 4) == 3 && M32(DATA(i) + 0x30) == 0x80000001u);
    RET(1, 4);
}

#define UNEXPECTED(fn) void f_##fn(CPU *c) { (void)c; abort(); }
UNEXPECTED(5A0660) UNEXPECTED(5A5D40) UNEXPECTED(5A5D80) UNEXPECTED(5A5DD0)
UNEXPECTED(5A60D0) UNEXPECTED(5A6540) UNEXPECTED(A487B0)
UNEXPECTED(A51280) UNEXPECTED(F520BC) UNEXPECTED(ABB4C0) UNEXPECTED(ABB500) UNEXPECTED(ABB590)

static bool read_memory(void *context, uint32_t address, void *out, size_t size) {
    assert(context == MEM && (size == 1 || size == 4));
    if (address < 0x10000 || address > LIMIT - size || address == deny) return false;
    memcpy(out, MEM + address, size);
    return true;
}

static void object(uint32_t address, uint32_t table, uint32_t destructor) {
    M32(address) = table;
    M32(address + 4) = 1;
    M32(table) = destructor;
    M32(table + 4) = 0xab5360;
}

static void name(uint32_t address, const char *suffix, unsigned i) {
    M32(address - 4) = 1u + (uint32_t)strlen(suffix);
    M8(address) = 'a' + i;
    strcpy((char *)MEM + address + 1, suffix);
}

static void make_extra(unsigned i) {
    uint32_t source = H + 0x180, appended = H + 0x200;
    M32(source + 0x20) = 1;
    M32(source + 0x18) = appended;
    for (unsigned j = 0; j < 6; ++j) M32(POS(i) + j * 4) = j + 1;
    for (unsigned j = 0; j < 3; ++j) M32(appended + j * 4) = j + 7;
    uint32_t args[] = { SHAPE(i), source };
    constructing = OUTPUT(i);
    assert(call(0x5a7650, EXTRA(i), 2, args) == EXTRA(i));
    constructing = 0;
    assert(M32(EXTRA(i)) == 0x10be944 && M32(EXTRA(i) + 8) == FOD);
    assert(M32(EXTRA(i) + 0x14) == 2 && M32(EXTRA(i) + 0x10) == 3);
    assert(M32(EXTRA(i) + 0xc) == OUTPUT(i));
    for (unsigned j = 0; j < 9; ++j) assert(M32(OUTPUT(i) + j * 4) == j + 1);
    memset(MEM + POS(i), 0, 24);
    memset(MEM + OUTPUT(i), 0, 36);
    object(EXTRA(i), 0x10be944, 0x5a7820);
}

static void setup(void) {
    cpu.r[4] = STACK;
    cpu.r[1] = 0x1234;
    cpu.fs_base = TEB;
    M32(TEB + 4) = GUEST_STACK_BASE + GUEST_STACK_SIZE - 64;
    M32(TEB + 8) = GUEST_STACK_BASE;
    M32(TEB + 0x18) = TEB;
    M32(TEB + 0x24) = TID;
    M32(TEB + 0x2c) = TEB + 0x1000;
    M32(TEB + 0x1000) = TLS;
    M32(TLS + 0x4ac) = 27;
    M32(0x106b150) = INCREMENT;
    M32(0x106b154) = DECREMENT;
    M32(0x106b14c) = CAS;
    M32(0x106b20c) = THREAD_ID;
    M32(0x106b148) = WAIT;
    M32(0x106b144) = TICK;
    assert(call(0x5a4790, MANAGER, 0, NULL) == MANAGER);
    assert(M32(0x12e3538) == MANAGER && M32(TABLE + 0x10) == SENTINEL);
    M32(TABLE + 4) = 8;
    M32(TABLE + 0x18) = BUCKETS;
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t crc = i;
        for (unsigned j = 0; j < 8; ++j)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        M32(0x110d240 + i * 4) = crc;
    }
    object(FACE, 0x10bea8c, 0x5a8a60);
    M32(0x10bea8c + 0x9c) = 0xaae1d0;
    M32(0x1117e6c + 0x9c) = 0xaaf450;
    M32(0x1117e6c + 0x20) = 0xc707b0;
    M32(0x10a2f74 + 0x10) = M32(0x10a2e08 + 0x10) = 0x4f8ca0;
    M32(FACE + 0xac) = CHILDREN;
    M32(FACE + 0xb0) = 3 | (3u << 16);
    /* Place the empty-TRI accessory between ordinary participating parts. */
    M32(LIST) = PART(0);
    M32(LIST + 4) = PART(2);
    M32(LIST + 8) = PART(1);
    M32(KEY_SLOT) = FOD;
    M32(FOD - 4) = 3;
    memcpy(MEM + FOD, "FOD", 4);
    for (unsigned i = 0; i < 3; ++i) {
        name(PATH(i), ".nif", i);
        name(TRI_PATH(i), ".tri", i);
        name(NAME(i), "Shape", i);
        M32(PART(i)) = 0x10a2e84;
        M8(PART(i) + 0x12) = 0x0c;
        M32(PART(i) + 0x1c) = 0x10a2f74;
        M32(PART(i) + 0x20) = PATH(i);
        M32(PART(i) + 0x78) = 0x10a2e08;
        M32(PART(i) + 0x7c) = i < 2 ? TRI_PATH(i) : 0;
        M32(PART(i) + 0x94) = NAME(i);
        M32(CHILDREN + 4 * i) = SHAPE(i);
        object(SHAPE(i), 0x1117e6c, 0xc9e200);
        M32(SHAPE(i) + 8) = NAME(i);
        M32(SHAPE(i) + 0x10) = EXTRAS(i);
        M32(SHAPE(i) + 0x14) = 2 | (2u << 16);
        M32(EXTRAS(i)) = EXTRA(i);
        M32(EXTRAS(i) + 4) = OTHER(i);
        M32(OTHER(i) + 8) = NAME(i);
        M32(SHAPE(i) + 0x18) = FACE;
        M32(SHAPE(i) + 0xb0) = DATA(i);
        object(DATA(i), 0x1118c0c, 0xac34d0);
        M16(DATA(i) + 8) = 2;
        M32(DATA(i) + 0x20) = POS(i);
        make_extra(i);
        object(ENTRY(i), 0x10be8cc, 0x5a6140);
        M32(ENTRY(i) + 8) = MODEL(i);
        object(MODEL(i), 0x10be8a8, 0x5a5e40);
        M32(MODEL(i) + 8) = PAYLOAD(i);
        M32(PAYLOAD(i)) = 1;
        M32(PAYLOAD(i) + 0x10) = TRI(i);
        M32(RESOURCE(i)) = 1;
        M32(RESOURCE(i) + 0x2c) = TRI(i);
        const uint32_t args[] = {H, PATH(i)};
        call(0xa4a570, 0, 2, args);
        hashes[i] = M32(H);
        assert(!(hashes[i] & 7)); /* All three keys start on the same chain. */
        uint32_t bucket = BUCKETS + 12 * i;
        M32(bucket) = PATH(i);
        M32(bucket + 4) = ENTRY(i);
        M32(bucket + 8) = i < 2 ? bucket + 12 : SENTINEL;
    }
    M32(DATA(1) + 0x3c) = RENDERER; /* CPU mode in a renderer-associated shape. */
}

static bool acquire(void) {
    return ece_geometry_acquire(&lease, &cpu, FACE, LIST, 3, read_memory, MEM);
}

static void check_refs(bool active) {
    uint32_t refs_expected = active ? 2 : 1;
    assert(!M32(MANAGER + 0x30) && !M32(MANAGER + 0x34));
    assert(!M32(EXTRA_LOCK) && !M32(EXTRA_LOCK + 4));
    assert(!locked && held == (active ? 14u : 0u) && M32(FACE + 4) == refs_expected);
    for (unsigned i = 0; i < 3; ++i) {
        assert(M32(SHAPE(i) + 4) == refs_expected && M32(ENTRY(i) + 4) == refs_expected);
        assert(M32(MODEL(i) + 4) == refs_expected && M32(DATA(i) + 4) == (i < 2 ? refs_expected : 1));
        assert(M32(EXTRA(i) + 4) == (i < 2 ? refs_expected : 1));
        assert(!M32(DATA(i) + 0x30) && !M32(DATA(i) + 0x34));
        for (uint32_t j = 0; j < 6; ++j) assert(!M32(POS(i) + 4*j));
        for (uint32_t j = 0; j < 9; ++j) assert(!M32(OUTPUT(i) + 4*j));
    }
}

static void original(void) {
    assert(acquire() && !acquire() && ece_geometry_current(&lease));
    assert(lease.layout.count == 2 && lease.model_count == 3 && !interns && !ticks);
    assert(!M8(MANAGER + 0x38) && !M32(ENTRY(1) + 0xc));
    check_refs(true);
    for (unsigned i = 0; i < 3; ++i) {
        const EceGeometryModel *m = &lease.models[i];
        assert(m->geometry == SHAPE(i) && m->entry == ENTRY(i) && m->model == MODEL(i));
        assert(m->payload == PAYLOAD(i) && m->path == PATH(i) && m->linked_tri == TRI(i));
        assert(m->positions == (i < 2 ? (uint32_t)POS(i) : 0));
        if (i < 2) {
            uint32_t key = KEY_SLOT;
            assert(m->extra_key == FOD && m->extra == EXTRA(i));
            assert(call(0xab45f0, SHAPE(i), 1, &key) == m->extra);
            assert(m->extra_vertices == 2 && m->extra_capacity == 3);
            assert(call(0x5a73a0, m->extra, 1, &key) == m->extra_positions);
        }
        const uint32_t args[] = { FACE, M32(LIST + i * 4), MORPH_NAME, 0x3f000000 };
        call(0x5a4070, MANAGER, 4, args);
        assert(ece_geometry_current(&lease));
    }
    assert(visitor == 2 && ticks == 3 && interns == 3 && M32(TLS + 0x4ac) == 27);
    assert(M32(ENTRY(2) + 0xc) == 2 && M8(MANAGER + 0x38));
    check_refs(true);
    assert(ece_geometry_release(&lease) && !ece_geometry_release(&lease));
    check_refs(false);
}

static void absent_extra(void) {
    M32(EXTRAS(1)) = OTHER(1);
    M16(SHAPE(1) + 0x14) = 1;
    assert(acquire() && lease.models[1].extra_key == FOD);
    uint32_t key = KEY_SLOT;
    assert(!call(0xab45f0, SHAPE(1), 1, &key));
    assert(!lease.models[1].extra && !lease.models[1].extra_positions);
    assert(M32(EXTRA(1) + 4) == 1 && ece_geometry_release(&lease));
    M16(SHAPE(1) + 0x14) = 2;
    M32(EXTRAS(1)) = EXTRA(1);
    check_refs(false);
}

static void buffer_locks(void) {
    uint32_t write = 1, buffer = H + 0x80;
    assert(acquire() && ece_geometry_lock(&lease) && locked == 2);
    assert(!ece_geometry_lock(&lease) && !ece_geometry_current(&lease));
    for (unsigned i = 0; i < 2; ++i) {
        assert((uint8_t)call(0xac1010, DATA(i), 1, &write));
        assert(M32(DATA(i) + 0x30) == 0x80000002u);
        call(0xac10b0, DATA(i), 1, &buffer);
        assert(M32(buffer) == lease.models[i].positions && M32(buffer + 4) == 12);
        call(0xac1070, DATA(i), 1, &write);
        assert(M32(DATA(i) + 0x30) == 0x80000001u && M32(DATA(i) + 0x34) == TID);
    }
    assert(ece_geometry_unlock(&lease) && !ece_geometry_unlock(&lease));
    assert(ece_geometry_current(&lease) && ece_geometry_lock(&lease) && ece_geometry_release(&lease));
    check_refs(false);

    assert(acquire());
    fail_second = true;
    unsigned before = tries;
    assert(!ece_geometry_lock(&lease) && tries - before == 2);
    check_refs(true);
    fail_second = false;
    assert(!ece_geometry_current(&lease) && ece_geometry_release(&lease));
    assert(acquire());
    M8(RENDERER + 0xf) = 1;
    before = tries;
    assert(!ece_geometry_lock(&lease) && tries == before && ece_geometry_release(&lease));
    M8(RENDERER + 0xf) = 0;
    check_refs(false);
}

static void refused(uint32_t address, uint32_t bad) {
    uint32_t old = M32(address);
    M32(address) = bad;
    assert(!acquire() && !lease.layout.count && !lease.model_count);
    assert(M32(address) == bad);
    M32(address) = old;
    check_refs(false);
}

static void changed(uint32_t address, uint32_t next) {
    uint32_t old = M32(address);
    assert(acquire());
    M32(address) = next;
    assert(!ece_geometry_current(&lease));
    M32(address) = old;
    assert(!ece_geometry_current(&lease) && ece_geometry_release(&lease));
    check_refs(false);
}

static bool export_memory(void *ctx,uint32_t address,void *out,size_t n) {
    if(ctx!=MEM || !n || address<0x10000 || address>LIMIT || n>LIMIT-address) return false;
    memcpy(out,MEM+address,n);
    return true;
}
static void test_head_capture(void) {
    EceHeadExportMesh *mesh=calloc(1,sizeof *mesh);
    assert(mesh);
    exporting=true;
    for(unsigned i=0;i<3;++i) {
        M32(PART(i)+0x3c)=i+1;
        M32(POS(i))=0x3f000000;
        M16(DATA(i)+0x48)=1; M32(DATA(i)+0x4c)=3; M32(DATA(i)+0x50)=H+0x140+i*8;
        M16(H+0x140+i*8+2)=1; M32(SHAPE(i)+0x50)=0x3f800000;
    }
    assert(!ece_geometry_export_head(&cpu,FACE,PART(0),LIST,3,export_memory,MEM,mesh));
    assert(mesh->count==3 && mesh->shapes[0].is_face && !mesh->shapes[1].is_face && !held && !locked);
    for(unsigned i=0;i<3;++i) {
        EceHeadExportShape *s=&mesh->shapes[i];
        assert(s->vertices==2 && s->triangles==1 && s->indices[1]==1 && s->local[12]==1 &&
               !strcmp(s->model,(char*)MEM+PATH(i)) && !memcmp(s->xyz,MEM+POS(i),24) && s->xyz[0]==0.5f);
        M32(POS(i))=0;
        free(s->xyz);free(s->indices);free(s->normals);
    }
    mesh->count=0;
    M32(SHAPE(1)+0x18)=0;
    assert(ece_geometry_export_head(&cpu,FACE,PART(0),LIST,3,export_memory,MEM,mesh)==ENOTSUP && !held && !locked);
    M32(SHAPE(1)+0x18)=FACE;
    fail_second=true;
    assert(ece_geometry_export_head(&cpu,FACE,PART(0),LIST,3,export_memory,MEM,mesh)==EBUSY && !held && !locked);
    fail_second=false;
    exporting=false;tries=0;
    free(mesh);
}
int main(void) {
    MEM = calloc(1, LIMIT);
    assert(MEM);
    setup();
    test_head_capture();
    CPU before = cpu;
    original();
    absent_extra();
    buffer_locks();
    refused(0x12e3538, MANAGER + 4);
    refused(0x106b150, DECREMENT);
    refused(0x1118c0c, 0);
    refused(0x10a2f74 + 0x10, 0);
    refused(TEB + 8, STACK - 8);
    deny = STACK - 4;
    assert(!acquire());
    deny = 0;
    refused(SHAPE(1) + 4, 0);
    refused(MODEL(1) + 4, INT32_MAX);
    refused(DATA(1), 0x1117e6c);
    refused(DATA(1) + 0x20, POS(0) + 4);
    refused(DATA(1) + 0x30, 0x80000001u);
    refused(EXTRA_LOCK, 1);
    refused(SHAPE(1) + 0x14, 0x10002);
    refused(EXTRAS(1) + 4, 0);
    refused(OTHER(1) + 8, FOD);
    refused(OTHER(1) + 8, FOD - 4);
    refused(EXTRA(1), 0x1117e6c);
    refused(EXTRA(1) + 0x14, 3);
    refused(EXTRA(1) + 0x10, 1);
    refused(EXTRA(1) + 0xc, POS(0));
    refused(EXTRA(1) + 0xc, OUTPUT(0) + 12);
    refused(KEY_SLOT, 0);
    refused(FOD, 0);
    refused(MANAGER + 0x30, 1);
    refused(TABLE + 4, 7);
    refused(BUCKETS + 24, PATH(0));
    refused(BUCKETS + 32, BUCKETS);
    refused(BUCKETS + 20, BUCKETS + 13);
    refused(BUCKETS + 20, SENTINEL); /* Cache miss for the empty-TRI part. */
    refused(MODEL(1) + 8, 0);
    refused(MODEL(1) + 8, PAYLOAD(0));
    refused(PAYLOAD(2), 0);
    deny = ENTRY(2) + 8;
    assert(!acquire());
    deny = 0;
    check_refs(false);
    changed(BUCKETS + 16, ENTRY(0));
    changed(PAYLOAD(1) + 0x10, TRI(0));
    changed(LIST + 4, 0);
    changed(SHAPE(1) + 0xb0, DATA(0));
    changed(DATA(1) + 0x20, POS(1) + 12);
    changed(EXTRA(1) + 0xc, OUTPUT(1) + 12);
    changed(EXTRA(1) + 0x10, 4);
    assert(acquire());
    EceGeometryLease copy = lease;
    assert(!ece_geometry_current(&copy) && !ece_geometry_release(&copy));
    current = NULL;
    assert(!ece_geometry_release(&lease));
    current = &cpu;
    cpu.r[4] -= 4;
    assert(!ece_geometry_release(&lease));
    cpu.r[4] += 4;
    assert(ece_geometry_release(&lease));
    check_refs(false);

    /* A detached buffer can lose its last independent owner. The original
     * NiPointer and DeleteThis routines must dispatch its exact destructor. */
    assert(acquire());
    M32(SHAPE(1) + 0xb0) = 0;
    --M32(DATA(1) + 4);
    assert(!ece_geometry_current(&lease) && ece_geometry_release(&lease));
    assert(deleted == 1 && !held && !locked);
    assert(!memcmp(&before, &cpu, sizeof cpu) && ticks == 3 && interns == 3 && visitor == 2);
    free(MEM);
    return 0;
}
