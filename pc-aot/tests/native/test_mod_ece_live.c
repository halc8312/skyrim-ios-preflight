/* SPDX-License-Identifier: GPL-3.0-only */
/* Real bridge, coordinator, editor, slot reader and preview. Only the
 * guest objects, resource sources, locks and setter below are authored. */
#include "mod_ece_live.h"
#include "classic_mod_layout.h"
#include "mod_ece_menu.h"
#include "mod_ece_slot.h"
#include "mod_racemenu_preset.h"
#include "mod_deploy.h"
#include "mod_ece_tri_host.h"
#include "mod_ece_quest.h"
#include "mod_ece_named.h"
#include "ece_extra_preview.h"
#include "ece_geometry_lease.h"
#include "ece_nose_edit.h"
#include "ece_tri_lease_stock.h"
#include "rt.h"

#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    ACTOR = 0x20000, BASE = 0x21000, RACE = 0x22000, MENU = 0x23000, MOVIE = 0x24000, ROOT = 0x25000,
    ROW = 0x26000, SLIDER = 0x27000, MORPHS = 0x28000, FACE = 0x29000, LIST = 0x2A000,
    LABEL = 0x2B000, DOWN = 0x2B010, UP = 0x2B020, SMILE = 0x2B030, PATH = 0x2B040,
    TEB = 0x2C000, TLS = 0x2D000, SAVE = 0x2E000, CHANGES = 0x2F000, PART = 0x30000,
    SHAPE = 0x30100, DATA = 0x30200, ENTRY = 0x30300, TRI = 0x30400, FOD = 0x30500,
    ORDER = 0x30600, TABLE = 0x30700, RECORDS = 0x31000, PACKED = 0x34000, CPU_XYZ = 0x40000,
    OUTPUT = 0x44000, FACE_PACKED = 0x50000, FACE_NAMES = 0xA0000, FACE_SLIDERS = 0xB0000,
    CHOSEN = 0x3F400000, LIMIT = 0x1C00000, STRIDE = 0x134
};

static unsigned VERTICES = 996, COUNT = 124;
uint8_t *MEM;
static CPU cpu = {.fs_base = TEB};
static const uint8_t profile[16] = {17};
static const char *python, *test;
static unsigned hashes, stock, lookups;
static bool active, held, locked;
static unsigned tri_ref, named_head_calls, named_aux_calls;
enum { AUX=0x100000 };
static unsigned AUX_VERTICES=141, AUX_RECORDS=27;
static bool eye_case(void) {return strstr(test,"world_named_eye")!=NULL;}
static bool multipart(void) {return strstr(test,"multipart")!=NULL || !strcmp(test,"world_named_eye");}
static SkyrimEceFaceCommit batch;
#define op (batch.anchor)
static uint32_t get(uint32_t a) { uint32_t n; memcpy(&n, MEM + a, 4); return n; }
static void put(uint32_t a, uint32_t n) { memcpy(MEM + a, &n, 4); }
static bool testing(const char *name) { return !strcmp(test, name); }
static bool face_test(void) { return !strncmp(test, "face_", 5); }
static float number(uint32_t address) {
    float f;
    memcpy(&f, MEM + address, sizeof f);
    return f;
}
static void set_number(uint32_t address, float value) { memcpy(MEM + address, &value, sizeof value); }
static unsigned row_index(unsigned field) { return SKYRIM_ECE_STOCK_FIELDS - 1 - field; }
static uint32_t face_row(unsigned field) { return FACE_SLIDERS + row_index(field) * STRIDE; }

static void scene(void) {
    put(0x1B2E8E4, ACTOR); put(ACTOR, 0x10D201C); put(0x10D201C + 0x184, 0x731590);
    put(ACTOR + 0x24, BASE); put(BASE, 0x10A5964); put(BASE + 0xC, 7);
    MEM[BASE + 0x12] = 0x2B; MEM[BASE + 0x24] = 1;
    put(ACTOR + 0x130, RACE); put(BASE + 0xC4, RACE); MEM[RACE + 0x12] = 0x0E; put(RACE + 0xC, 0x13746);
    put(BASE + 0x15C, MORPHS); put(BASE + 0x14C, LIST); MEM[BASE + 0x150] = 1;
    put(0x10A5964 + 0x28, 0x55B970); put(0x1B2E38C, SAVE); put(SAVE + 0x3E8, CHANGES);
    put(TEB + 0x2C, TEB + 0x100); put(TEB + 0x100, TLS);
    put(MENU, 0x10E7404); put(MENU + 8, MOVIE); put(MOVIE + 0x30, ROOT);
    MEM[MENU + 0x10] = 0x40; put(MENU + 0xF4, 1); put(MENU + 0xCC, ROW); put(MENU + 0xD4, 1);
    put(ROW, RACE); put(ROW + 4, SLIDER); put(ROW + 0xC, 1); MEM[ROW + 0x10] = 1;
    put(0x1B18B94, LABEL); put(SLIDER + 0x18, LABEL); put(SLIDER + 0x14, 2); put(SLIDER + 0x120, 1);
    put(SLIDER, 0xBF800000u); put(SLIDER + 4, 0x3F800000);
    strcpy((char *)MEM + LABEL, "Nose Height");
    strcpy((char *)MEM + DOWN, "NoseDown"); strcpy((char *)MEM + UP, "NoseUp");
    strcpy((char *)MEM + SMILE, "Smile");
    strcpy((char *)MEM + PATH, "actors/character/character assets/femaleheadchargen.tri");
    strcpy((char *)MEM + PATH + 128, "Actors\\Character\\Character Assets\\FemaleHead.nif");
    put(PART + 0x20, PATH + 128);
    put(0x12593B4, 2); put(0x12593B8, DOWN); put(0x12593BC, UP);
    put(LIST, PART); put(PART + 0xC, 0x51623); MEM[PART + 0x12] = 0x0C;
    put(PART + 0x3C, 1); put(PART + 0x7C, PATH); put(SHAPE + 0xB0, DATA); put(DATA + 8, VERTICES);
    put(ENTRY, 1); put(ENTRY + 0x2C, TRI); put(TRI, 0x10BE9D4); put(TRI + 4, 1);
    put(TRI + 8, TABLE); put(TRI + 0x44, ORDER); put(TRI + 0x48, COUNT);
    put(TABLE, RECORDS); put(TABLE + 8, COUNT);
    for (unsigned i = 0; i < COUNT; ++i) {
        MEM[ORDER + i] = (uint8_t)i;
        put(RECORDS + i * 36, SMILE);
    }
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t record = RECORDS + (12 + i) * 36, packed = PACKED + 0x2000 * i;
        put(record, i ? UP : DOWN); put(record + 8, packed);
        put(record + 12, 3 * VERTICES); put(record + 16, 3 * VERTICES);
        put(record + 20, 0x3F800000); put(record + 24, VERTICES); put(record + 28, VERTICES);
        put(packed, 1); /* First X changes by the weight. */
    }
}

/* The loaded character already has four saved face coefficients, a raw
 * option outside the supported 18 and four face part preset selectors. */
static void face_scene(void) {
    put(ROW + 4, FACE_SLIDERS);
    put(ROW + 0xC, SKYRIM_ECE_STOCK_FIELDS);
    for (unsigned i = 0; i < COUNT; ++i) {
        const uint32_t name = FACE_NAMES + 32 * i;
        snprintf((char *)MEM + name, 32, "Morph%u", i);
        put(RECORDS + i * 36, name);
    }
    unsigned ordinal = 16;
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        const uint32_t row = face_row(i);
        put(row, 0xBF800000); put(row + 4, 0x3F800000);
        put(row + 0x14, 2); put(row + 0x18, i == 1 ? LABEL : SMILE); put(row + 0x120, i);
        const float before = i < 4 ? -0.125f * (float)(i + 1) : 0.0f;
        set_number(MORPHS + 4 * i, before);
        set_number(row + 0x12C, before);

        const uint32_t pair = 0x12593A8 + 12 * i;
        put(pair, 2);
        for (unsigned j = 0; j < 2; ++j) {
            const unsigned record_index = i == 1 ? 12 + j : ordinal++;
            const uint32_t name = i == 1 ? (j ? UP : DOWN) : FACE_NAMES + 32 * record_index;
            const uint32_t record = RECORDS + 36 * record_index;
            const uint32_t deltas = FACE_PACKED + 0x2000 * (2 * i + j);
            put(pair + 4 * (j + 1), name);
            put(record, name); put(record + 8, deltas);
            if (VERTICES == 898 && i == 4 && !j) {
                strcpy((char *)MEM+FACE_NAMES+32*COUNT, "AbsentMaleOption");
                put(record, FACE_NAMES+32*COUNT);
            }
            put(record + 12, 3 * VERTICES); put(record + 16, 3 * VERTICES);
            put(record + 20, 0x3F800000); put(record + 24, VERTICES); put(record + 28, VERTICES);
            put(deltas, 1); /* Authored one-axis morph of magnitude 1. */
        }
    }
    for (unsigned i = SKYRIM_ECE_STOCK_FIELDS; i < SKYRIM_ECE_STOCK_FIELDS + 5; ++i)
        put(MORPHS + 4 * i, 0x1234 + i);
    set_number(OUTPUT, 1.25f);
}

CPU *rt_current_cpu(void) { return &cpu; }
uint32_t rt_invoke(CPU *c, uint32_t fn, int n, const uint32_t *args) {
    assert(c == &cpu && !locked);
    switch (fn) {
    case 0x44D240: assert(!n && c->r[1] == ACTOR); return BASE;
    case 0x731590: assert(!n && c->r[1] == ACTOR); return FACE;
    case 0x5681C0: assert(!n && c->r[1] == BASE); return 0;
    case 0x87F6E0: {
        assert(n == 2 && c->r[1] == MENU && held && tri_ref);
        if (face_test()) {
            assert(stock < batch.fields && args[1] == batch.edit[stock].index && args[0] == batch.edit[stock].bits);
            const unsigned field = batch.edit[stock++].field;
            const float before = number(MORPHS + 4 * field);
            if (testing("face_partial") && stock == 2) {
                put(MORPHS + 4 * field, args[0]); /* Incomplete second update. */
                return 0;
            }
            put(MORPHS + 4 * field, args[0]); put(face_row(field) + 0x12C, args[0]);
            const float chosen = number(MORPHS + 4 * field);
            set_number(OUTPUT, number(OUTPUT) + fabsf(chosen) - fabsf(before));
            return 0;
        }
        assert(n == 2 && args[0] == CHOSEN && !args[1] && c->r[1] == MENU && !stock && held && tri_ref);
        ++stock;
        put(MORPHS + 4, CHOSEN); put(SLIDER + 0x12C, CHOSEN);
        if (!testing("partial")) put(OUTPUT, CHOSEN);
        return 0;
    }
    default: abort();
    }
}

bool ece_geometry_acquire(EceGeometryLease *g, CPU *c, uint32_t face, uint32_t list, uint32_t count,
                          EceNoseRead read, void *ctx) {
    assert(!held && !active && c == &cpu && face == FACE && list == LIST && count == (multipart()?2u:1u) && read && ctx == c);
    g->model_count = g->layout.count = 1;
    g->layout.parts[0] = (EceHeadPart){PART, SHAPE, DATA, PATH, VERTICES};
    g->models[0] = (EceGeometryModel){.part = PART, .geometry = SHAPE, .linked_tri = TRI, .positions = CPU_XYZ,
        .extra = FOD, .extra_positions = OUTPUT, .extra_vertices = VERTICES, .extra_capacity = VERTICES};
    if (multipart()) {
        g->model_count=g->layout.count=2;
        g->layout.parts[1]=(EceHeadPart){AUX+PART,AUX+SHAPE,AUX+DATA,AUX+PATH,AUX_VERTICES};
        g->models[1]=(EceGeometryModel){.part=AUX+PART,.geometry=AUX+SHAPE,.linked_tri=AUX+TRI,
            .positions=AUX+CPU_XYZ,.extra=AUX+FOD,.extra_positions=AUX+OUTPUT,.extra_vertices=AUX_VERTICES,
            .extra_capacity=AUX_VERTICES};
    }
    held = true;
    return true;
}
bool ece_geometry_current(const EceGeometryLease *g) { assert(g && held && !locked); return true; }
bool ece_geometry_lock(EceGeometryLease *g) { assert(ece_geometry_current(g)); locked = true; return true; }
bool ece_geometry_unlock(EceGeometryLease *g) { assert(g && held && locked); locked = false; return true; }
bool ece_geometry_release(EceGeometryLease *g) {
    assert(held && !locked && !active);
    held = false;
    memset(g, 0, sizeof *g);
    return true;
}

bool ece_tri_stock_active(void) { return active; }
bool ece_tri_stock_begin(CPU *c, EceNoseRead read, void *ctx) {
    (void)ctx;
    assert(c == &cpu && !active && !locked && read);
    active = true;
    return true;
}
bool ece_tri_stock_current(CPU *c) { assert(c == &cpu && active && !locked); return true; }
uint32_t ece_tri_stock_lookup(CPU *c, uint32_t path, uint16_t n) {
    uint32_t off=path==AUX+PATH?AUX:0;
    assert(ece_tri_stock_current(c) && path==off+PATH && n==(off?AUX_VERTICES:VERTICES));
    ++tri_ref; ++lookups; put(off+ENTRY,2);
    return off+ENTRY;
}
bool ece_tri_stock_release(CPU *c, uint32_t entry) {
    assert(ece_tri_stock_current(c) && tri_ref && (entry==ENTRY || (multipart() && entry==AUX+ENTRY)));
    --tri_ref; put(entry,1);
    return true;
}
bool ece_tri_stock_end(CPU *c) { assert(ece_tri_stock_current(c) && !tri_ref); active = false; return true; }
uint64_t skyrim_ece_tri_part_source(const CPU *c, uint32_t path, uint32_t entry, uint32_t tri, SkyrimEcePartInfo *out) {
    bool aux=path==AUX+PATH;
    unsigned off=aux?AUX:0;
    assert(c==&cpu && tri_ref && !locked && path==off+PATH && entry==off+ENTRY && tri==off+TRI);
    *out=(SkyrimEcePartInfo){aux?AUX_VERTICES:VERTICES,aux?AUX_RECORDS:COUNT,13,12};
    return testing("source") ? 0 : 71;
}

/* Invoke the test interpreter directly. Hash the bytes passed by the
 * bridge; never substitute the selection's recorded digest. */
static bool hash_bytes(const void *bytes, size_t n, uint8_t digest[32]) {
    assert(!locked && !held && n);
    FILE *source = tmpfile();
    assert(source && fwrite(bytes, 1, n, source) == n && !fflush(source) && !fseek(source, 0, SEEK_SET));
    int fd[2], status;
    assert(pipe(fd) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(fd[0]);
        if (dup2(fd[1], STDOUT_FILENO) < 0 || dup2(fileno(source), STDIN_FILENO) < 0) _exit(1);
        close(fd[1]);
        execl(python, python, "-I", "-c", "import hashlib,sys; "
              "sys.stdout.buffer.write(hashlib.sha256(sys.stdin.buffer.read()).digest())", (char *)NULL);
        _exit(1);
    }
    close(fd[1]);
    FILE *input = fdopen(fd[0], "rb");
    assert(input && fread(digest, 1, 32, input) == 32 && !fclose(input));
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(!fclose(source));
    ++hashes;
    return true;
}

static bool notify(enum SkyrimEceCommitEvent event) {
    CPU saved = cpu;
    bool ok = skyrim_ece_live_notify(&cpu, event, MENU, &op);
    assert(!held && !active && !tri_ref && !locked && !memcmp(&saved, &cpu, sizeof cpu));
    return ok;
}

static bool read_memory(void *ctx, uint32_t address, void *out, size_t size) {
    assert(!ctx);
    if (address < 0x10000 || (uint64_t)address + size > LIMIT) return false;
    memcpy(out, MEM + address, size);
    return true;
}

static void menu_checks(void) {
    SkyrimEceCommit expected = {.ticket = 17, .bits = CHOSEN};
    assert(skyrim_ece_menu_descriptors(read_memory, NULL, MENU, &expected));
    assert(expected.actor == ACTOR && expected.base == BASE && expected.movie == MOVIE &&
           expected.table == SLIDER && expected.count == 1 && !expected.index &&
           expected.ticket == 17 && expected.bits == CHOSEN);
    memcpy(MEM + SLIDER + 0x134, MEM + SLIDER, 0x134);
    const uint32_t bad[][2] = {
        {BASE + 0x24, 0}, {RACE + 0xC, 0}, {MENU + 0xCC, 0xFFFFFFFC}, {MENU + 0xE4, 1},
        {ROW + 4, LIMIT - 8}, {ROW + 0x10, 0}, {ROW + 0xC, 2}, {ROW + 0xC, 257}, {MOVIE + 0x30, 0},
        {SLIDER + 0x18, 0}, {SLIDER + 0x120, 0}, {SLIDER + 0x12C, 0x7FC00000}
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        uint32_t address = bad[i][0], was = get(address);
        SkyrimEceCommit copy = expected;
        put(address, bad[i][1]);
        assert(!skyrim_ece_menu_descriptors(read_memory, NULL, MENU, &copy));
        assert(copy.ticket == expected.ticket && copy.table == expected.table && copy.count == expected.count);
        put(address, was);
    }
}

static bool marked(void) { return access("profile/.ece-edit-pending", F_OK) == 0; }
static const char slot[] = "profile/Documents/My Games/Skyrim/CME_save/_1_commonTriRaces.slot";
static void claim(const uint8_t digest[32]) {
    SkyrimEceChoice choice = {.kind = SKYRIM_ECE_IMPORTED, .index = 1, .nose_height = 0.75f};
    if (testing("bundled")) { choice.kind = SKYRIM_ECE_BUNDLED; choice.index = 0; }
    if (testing("value")) choice.nose_height = 0.25f;
    memcpy(choice.digest, digest, 32);
    SkyrimEceView selected, before = skyrim_ece_request_snapshot();
    assert(before.enabled && !before.menu_open && !before.quarantined);
    assert(skyrim_ece_request_select(&before, SKYRIM_ECE_NEXT_OPEN, &choice, &selected));
    assert(!skyrim_ece_request_confirm(&selected));
    assert(!notify(SkyrimEceCommitTick)); /* Open, without implicitly confirming. */
    selected = skyrim_ece_request_snapshot();
    assert(selected.menu_open && selected.status == SKYRIM_ECE_SELECTED);
    assert(skyrim_ece_request_confirm(&selected) && !skyrim_ece_request_confirm(&selected));
    assert(notify(SkyrimEceCommitTick) && !notify(SkyrimEceCommitTick));
    assert(op.ticket == selected.serial && op.table == SLIDER && !op.index && op.count == 1);
    assert(!stock && !hashes && !lookups && !marked());
}

static void before_dispatch(void) {
    if (testing("bytes")) {
        /* Same parsed value, different bytes after confirmation. */
        FILE *f = fopen(slot, "ab");
        assert(f && fputc('\n', f) != EOF && !fclose(f));
    }
    if (testing("missing")) assert(!unlink(slot));
    if (testing("cancel")) assert(skyrim_ece_request_cancel(op.ticket));
    if (testing("pre_load")) skyrim_ece_live_retire(NULL, 0);
    if (testing("pre_reset")) assert(!notify(SkyrimEceCommitReset));
    if (testing("pre_root")) put(MOVIE + 0x30, ROOT + 4);
    if (testing("pre_morphs")) put(BASE + 0x15C, MORPHS + 4);
    if (testing("pre_bits")) op.bits ^= 1;
    if (testing("ticket")) {
        ++op.ticket;
        assert(!notify(SkyrimEceCommitDispatch));
        --op.ticket;
        assert(skyrim_ece_request_cancel(op.ticket));
    }
    assert(!notify(SkyrimEceCommitDispatch));
    assert(!notify(SkyrimEceCommitFailed));
    SkyrimEceView v = skyrim_ece_request_snapshot();
    assert(!stock && !marked() && !v.quarantined && !ece_nose_edit_must_discard());
    if (testing("bytes") || testing("value")) assert(hashes == 1 && !lookups);
    if (testing("unchanged")) assert(v.status == SKYRIM_ECE_UNCHANGED && hashes == 1);
    else assert(v.status == SKYRIM_ECE_REFUSED || v.status == SKYRIM_ECE_DROPPED ||
                v.status == SKYRIM_ECE_CANCELLED);
}

static void quarantine(void) {
    (void)notify(SkyrimEceCommitFailed);
    SkyrimEceView v = skyrim_ece_request_snapshot();
    assert(v.quarantined && v.status != SKYRIM_ECE_APPLIED && marked() && ece_nose_edit_must_discard());
    assert(!notify(SkyrimEceCommitDispatch) && !notify(SkyrimEceCommitTick));
    skyrim_ece_live_retire(NULL, v.scope.profile_generation);
    assert(skyrim_ece_request_snapshot().quarantined && stock == 1);
}

static void after_dispatch(void) {
    bool dispatched = notify(SkyrimEceCommitDispatch);
    assert(hashes == 1 && lookups == 2 && stock == 1 && marked());
    assert(get(MORPHS + 4) == CHOSEN && get(SLIDER + 0x12C) == CHOSEN);
    if (testing("partial")) {
        /* Recognizable incomplete write. Without an exclusive owner the
         * real editor leaves even the two known scalar stores alone. */
        assert(!dispatched && !get(OUTPUT));
        quarantine();
        return;
    }
    assert(dispatched && get(OUTPUT) == CHOSEN && !get(CPU_XYZ));
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_GEOMETRY_VERIFIED);
    if (testing("post_load")) skyrim_ece_live_retire(NULL, 0);
    if (testing("post_reset")) assert(!notify(SkyrimEceCommitReset));
    if (testing("post_root")) put(MOVIE + 0x30, ROOT + 4);
    if (testing("post_bits")) op.bits ^= 1;
    if (testing("post_npc")) put(MORPHS + 4, 0);
    if (testing("post_shown")) put(SLIDER + 0x12C, 0);
    if (testing("post_pointer")) {
        put(MORPHS + 8, CHOSEN);
        put(BASE + 0x15C, MORPHS + 4); /* Same scalar, different storage. */
    }
    if (!strncmp(test, "post_", 5)) { assert(!notify(SkyrimEceCommitCurrent)); quarantine(); return; }
    if (testing("duplicate")) { assert(!notify(SkyrimEceCommitDispatch) && hashes == 1); quarantine(); return; }
    assert(notify(SkyrimEceCommitCurrent) && notify(SkyrimEceCommitUI));
    if (testing("double_ui")) { assert(!notify(SkyrimEceCommitUI)); quarantine(); return; }
    if (testing("no_mark")) { assert(!notify(SkyrimEceCommitActor)); quarantine(); return; }
    assert(notify(SkyrimEceCommitMark) && notify(SkyrimEceCommitActor));
    if (testing("marker")) {
        assert(!rename("profile/.ece-edit-pending", "profile/old-marker"));
        int new_fd = open("profile/.ece-edit-pending", O_WRONLY | O_CREAT | O_EXCL, 0600);
        assert(new_fd >= 0 && !close(new_fd));
        assert(!notify(SkyrimEceCommitEnd));
        quarantine();
        return;
    }
    assert(notify(SkyrimEceCommitEnd) && !marked());
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_APPLIED);
    assert(!notify(SkyrimEceCommitEnd) && !notify(SkyrimEceCommitDispatch) && !notify(SkyrimEceCommitTick));
    assert(stock == 1 && hashes == 1 && !ece_nose_edit_must_discard());
    assert(!notify(SkyrimEceCommitReset) && !skyrim_ece_request_snapshot().menu_open);
    assert(!skyrim_ece_request_snapshot().quarantined);
}

static bool apply_test_record(CPU *c, const SkyrimEceVertexTarget *t, float scale,
                              const int16_t *offset, unsigned n, bool *consumed) {
    unsigned off=t->part==AUX+PART?AUX:0;
    unsigned count=off?AUX_RECORDS:COUNT;
    assert(c==&cpu && held && active && tri_ref && !locked && n==(off?AUX_VERTICES:VERTICES));
    assert(t->actor==ACTOR && t->part==off+PART && t->face==FACE && t->tri==off+TRI &&
           t->geometry==off+SHAPE && t->model_data==off+DATA && t->record==off+RECORDS+(count-1)*36);
    if (off) ++named_aux_calls; else ++named_head_calls;
    if (off && testing("world_named_multipart_rollback")) return false;
    assert(isfinite(scale) && scale!=0);
    *consumed = true;
    if (!testing("face_vertex_no_write"))
        for (unsigned i=0; i<3*n; ++i) set_number(off+OUTPUT+4*i, (float)((double)number(off+OUTPUT+4*i)+(double)offset[i]*scale));
    if (testing("face_vertex_cannot_verify")) set_number(OUTPUT,113.f);
    if (testing("face_vertex_failed_after_write") && named_head_calls==1) return false;
    return true;
}

static const char *fixture_quest;
static const char *forced_quest;
static uint64_t clock_ns = UINT64_C(1000000000);
static bool player_unavailable;
uint64_t skyrim_mobile_now(void) { return clock_ns; }
bool skse_ece_quest_player(CPU *c, uint32_t *race_id,unsigned *sex,bool *preset33) {
    assert(c==&cpu);
    if (player_unavailable) return false;
    *race_id=get(RACE+0xc); *sex=MEM[BASE+0x24]&1; *preset33=true;
    return true;
}
bool skse_ece_quest_read(CPU *c, uint32_t registry, char *result, size_t *length) {
    assert(c==&cpu && registry==0xb2000);
    const char *text=forced_quest?forced_quest:fixture_quest;
    if (!text) return false;
    *length=strlen(text);
    memcpy(result,text,*length+1);
    return true;
}
static bool play_quest(const char *message) {
    enum {VM=0xB2000,SP=0xB2500,REF=0xB2800,MOVIE_NAME=0xB3000,RACE_NAME=0xB3800};
    CPU saved=cpu;
    cpu.r[4]=SP;
    put(SP+4,VM); put(SP+8,42); put(SP+16,REF); put(REF,MOVIE_NAME);
    strcpy((char *)MEM+RACE_NAME,"Nord localise");
    put(RACE+0x18,RACE_NAME);
    strcpy((char *)MEM+MOVIE_NAME,message);
    bool intercepted=skyrim_ece_live_notify(&cpu,SkyrimEceCommitQuestRestore,0,NULL);
    cpu=saved;
    const char *comma=strchr(message,',');
    fixture_quest=comma?comma+1:NULL;
    (void)skyrim_ece_live_notify(&cpu, SkyrimEceCommitTaskQueue, 0, NULL);
    return intercepted;
}

static unsigned quest_polls,quest_cancels;
bool skyrim_ece_quest_edit_vertices(CPU *c,const EceSlotVertices *v) {
    assert(c==&cpu && v->nonzero==1 && v->vertex_num==996 && v->offset[0].present &&
           !held && !active && !tri_ref && !locked);
    return ++quest_polls==2;
}
void skyrim_ece_quest_cancel_edit(void) {++quest_cancels;}

int skse_ece_quest_menu_mode(CPU *c) { assert(c==&cpu); return (testing("world_named_x2") || testing("world_named_step")) ? 2 : 1; }
bool skyrim_ece_quest_edit_named_scaled(CPU *c,unsigned id,int value) {
    assert(c==&cpu && (testing("world_named_x2") || testing("world_named_step")) && id==92 && value==-150);
    SkyrimVmScope vm;
    const char *wire="version,2,92,-1.50";
    assert(skyrim_vm_scope_current(&vm));
    return skyrim_ece_quest_accept_wire(&vm,get(RACE+0xc),MEM[BASE+0x24]&1,wire,strlen(wire));
}

bool skyrim_ece_quest_edit_named(CPU *c,unsigned id,int value) {
    assert(c==&cpu && id==(eye_case()?65u:(VERTICES==996?92u:4601u)) && value==-50 && !held && !active && !tri_ref && !locked);
    SkyrimVmScope vm;
    char wire[64];
    snprintf(wire,sizeof wire,"version,2,%u,-0.50%s",id,testing("world_named_multipart")?",-800,996,800,0,-10000,11632511":"");
    assert(skyrim_vm_scope_current(&vm));
    return skyrim_ece_quest_accept_wire(&vm,get(RACE+0xc),MEM[BASE+0x24]&1,wire,strlen(wire));
}

static void try_named(void) {
    enum {ROOT3=0xB4000};
    put(ACTOR+0x44,0xB5000); put(0xB5020,ROOT3);
    put(ACTOR+0x88,0xB6000); put(0xB6004,0xB7000); put(0xB70e0,FACE);
    strcpy((char *)MEM+FACE_NAMES,"NoseType33");put(RECORDS+(COUNT-1)*36,FACE_NAMES);
    SkyrimEceFodEvent birth={.shape=SHAPE,.model=DATA,.extra=FOD,.positions=OUTPUT};
    SkyrimEceVertexCommit call={.anchor={.actor=ACTOR},.apply=apply_test_record};
    skyrim_vm_epoch_registered(0xB2000);
    assert(!notify(SkyrimEceCommitTickVertex));
    unsigned field=eye_case()?65u:(VERTICES==996?92u:4601u);
    char original[64];
    snprintf(original,sizeof original,"Nord localise,version,2,%u,0.50",field);
    assert(play_quest(original));
    SkyrimEceNamedControls controls;
    bool listed=skyrim_ece_named_list(get(RACE+0xc),MEM[BASE+0x24]&1,&controls);
    if (testing("world_named_bad_source") || testing("world_named_bad_option")) {assert(!listed);return;}
    bool doubled=testing("world_named_x2") || testing("world_named_step");
    assert(listed && controls.limit==(doubled?200:100) && controls.step==(testing("world_named_step")?5:10));
    unsigned supported=0;
    for (unsigned k=0;k<ECE_NAMED_COUNT;++k) if (ece_extra_human_group((int)controls.rows[k].id)<=ECE_HUMAN_ECE_CME) supported+=controls.rows[k].editable;
    unsigned expect=(strstr(test,"elf")?57:67)-(VERTICES==898);
    assert(listed && supported>=expect && supported<=67);
    assert(controls.rows[ece_named_index(65)].editable && controls.rows[ece_named_index(65)].sides==3);
    int i=ece_named_index(field);
    assert(listed && i>=0 && controls.rows[i].id==field && controls.rows[i].editable && controls.rows[i].hundredths==50);
    assert(!strcmp(controls.rows[i].label,eye_case()?"$CME_EyeballSize":VERTICES==996?"$CME_NoseHoleSlope":"$RANs_ForeheadBackForward"));
    if (multipart()) {
        put(BASE+0x150,2); put(LIST+4,AUX+PART); put(AUX+PART+0xc,0x55333);
        put(AUX+ENTRY+0x2c,AUX+TRI); put(AUX+TRI+8,AUX+TABLE); put(AUX+TABLE,AUX+RECORDS);
        put(AUX+TABLE+8,AUX_RECORDS); put(AUX+RECORDS+36*(AUX_RECORDS-1),FACE_NAMES);
        strcpy((char *)MEM+AUX+PATH,eye_case()?"actors/character/character assets/eyesfemalechargen.tri":"actors/character/character assets/mouth/mouthhumanfchargen.tri");
        SkyrimEceFodEvent extra={.shape=AUX+SHAPE,.model=AUX+DATA,.extra=AUX+FOD,.positions=AUX+OUTPUT};
        assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&extra.anchor));
    }
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&birth.anchor));
    if (multipart()) {
        assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor)); /* Fetch sources outside lease. */
        for (unsigned k=0;k<29;++k) assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
        if (testing("world_named_multipart_tampered") || testing("world_named_multipart_rollback")) {
            assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
            for (unsigned i=0;i<3*VERTICES;++i) assert(number(OUTPUT+4*i)==0);
            for (unsigned i=0;i<3*AUX_VERTICES;++i) assert(number(AUX+OUTPUT+4*i)==0);
            if (testing("world_named_multipart_rollback")) assert(named_head_calls>=2 && named_aux_calls==1);
            else assert(!named_head_calls && !named_aux_calls);
            assert(!ece_nose_edit_must_discard());
            return;
        }
    }
    if (testing("world_named_eye_missing")) {
        SkyrimEceView v=skyrim_ece_request_snapshot();
        assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
        assert(skyrim_ece_named_request(&v,field,-50));
        assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL));
        for (unsigned j=0;j<40;++j) assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
        assert(skyrim_ece_named_status()==SKYRIM_ECE_NAMED_SAVED && !named_head_calls && !named_aux_calls);
        for (unsigned j=0;j<3*VERTICES;++j) assert(number(OUTPUT+4*j)==0);
        return;
    }
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
    FILE *f=fopen("named-expected","rb");
    float expected[3*996];
    size_t bytes=3*VERTICES*sizeof(float);
    assert(f && fread(expected,bytes,1,f)==1 && !memcmp(expected,MEM+OUTPUT,bytes));
    float sculpt=0;
    FILE *aux=multipart()?fopen("mouth-expected","rb"):NULL;
    float auxdata[3*AUX_VERTICES];
    if (multipart()) {
        assert(aux && fread(auxdata,sizeof auxdata,1,aux)==1 && !memcmp(auxdata,MEM+AUX+OUTPUT,sizeof auxdata));
    }
    if (multipart() && !eye_case()) {
        assert(play_quest("Nord localise,version,2,92,0.50,-800,996,800,0,-10000,11632511"));
        assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
        sculpt=number(OUTPUT);
        assert(sculpt>0 && sculpt<2);
        for (uint32_t k=1;k<=160;++k) {
            SkyrimEceFodEvent npc={.shape=0x702000+16*k,.model=0x704000+16*k,
                .extra=0x706000+16*k,.positions=0x708000+16*k};
            assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&npc.anchor));
        }
    }
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
    SkyrimEceView view=skyrim_ece_request_snapshot();
    assert(!skyrim_ece_named_request(&view,field,doubled?201:101) &&
        skyrim_ece_named_request(&view,field,doubled?-150:-50));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL) && skyrim_ece_named_status()==SKYRIM_ECE_NAMED_SAVED);
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor)); /* Remove positive. */
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor)); /* Apply negative. */
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
    assert(skyrim_ece_named_status()==SKYRIM_ECE_NAMED_APPLIED);
    if (eye_case()) assert(!named_head_calls && named_aux_calls==3);
    assert(fread(expected,bytes,1,f)==1);
    expected[0]+=sculpt;
    assert(!memcmp(expected,MEM+OUTPUT,bytes));
    if (sculpt) {
        assert(play_quest("Nord localise,version,2,92,-0.50"));
        assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,0,&call.anchor));
        expected[0]-=sculpt;
        assert(!memcmp(expected,MEM+OUTPUT,bytes));
    }
    if (aux) {
        assert(fread(auxdata,sizeof auxdata,1,aux)==1 && !memcmp(auxdata,MEM+AUX+OUTPUT,sizeof auxdata));
        fclose(aux);
    }
    fclose(f);
}

static void try_world(void) {
    enum { WORLDROOT=0xB4000, LOADED=0xB5000, PROCESS=0xB6000, MIDDLE=0xB7000 };
    put(ACTOR+0x44,LOADED); put(LOADED+0x20,WORLDROOT);
    put(ACTOR+0x88,PROCESS); put(PROCESS+4,MIDDLE); put(MIDDLE+0xe0,FACE);
    strcpy((char *)MEM+FACE_NAMES,"NoseType33");put(RECORDS+(COUNT-1)*36,FACE_NAMES);
    SkyrimEceFodEvent event={.shape=SHAPE,.model=DATA,.extra=FOD,.positions=OUTPUT};
    SkyrimEceVertexCommit call={.anchor={.actor=ACTOR},.apply=apply_test_record};
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&event.anchor));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    skyrim_vm_epoch_registered(0xB2000);
    assert(!play_quest("opening.bik") && !play_quest("Nord localise,ordinary.bik"));
    assert(!play_quest("Other,version,2,-800,996,800,0,-10000,14876543"));
    const unsigned big=(227u<<16)|(127u<<8)|127u, small=(177u<<16)|(127u<<8)|127u;
    char movie[128];
    snprintf(movie,sizeof movie,"Nord localise,version,2,-800,996,800,0,-10000,%u",big);
    put(ACTOR+0x130,RACE+0x40);
    assert(!play_quest(movie));
    put(ACTOR+0x130,RACE);
    forced_quest="version,2,-46,42";
    assert(play_quest(movie));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    forced_quest=NULL;
    player_unavailable=true;
    assert(play_quest(movie));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    player_unavailable=false;
    clock_ns+=UINT64_C(300000000);
    (void)skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL);
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    for (unsigned i=0;i<91;++i) assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)>0.99f && number(OUTPUT)<=1.f && !held && !tri_ref && !active);
    const float first=number(OUTPUT);
    snprintf(movie,sizeof movie,"Nord localise,version,2,-800,996,800,0,-10000,%u",small);
    assert(play_quest(movie));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    float smaller=number(OUTPUT);
    assert(smaller>0.49f && smaller<=0.5f && smaller<first);
    for (unsigned i=0;i<31;++i) assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)==smaller);
    assert(play_quest("Nord localise,version,2,-46,42"));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)==0);
    assert(play_quest(movie));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)==smaller);
    /* A new payload may not overwrite external edits to the existing head. */
    set_number(OUTPUT,0.75f);
    snprintf(movie,sizeof movie,"Nord localise,version,2,-800,996,800,0,-10000,%u",big);
    assert(play_quest(movie) && !skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)==0.75f);
    snprintf(movie,sizeof movie,"Nord localise,version,2,-800,996,800,0,-10000,%u",small);
    assert(play_quest(movie));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodRetiring,0,&event.anchor));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    /* Same addresses after destruction, but a genuinely new FOD. */
    set_number(OUTPUT,0.f);
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&event.anchor));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT+4,&call.anchor));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)>0.49f && number(OUTPUT)<=0.5f);
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&event.anchor));
    skyrim_vm_epoch_before_revert(SKYRIM_VM_REVERT_LOAD);
    skyrim_ece_live_retire(NULL, 0);
    skyrim_vm_epoch_after_load(1);
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    /* After loading another save, the restored real quest may precede
     * scene construction. The previous save's hash and receipt are gone. */
    set_number(OUTPUT,0.0f);
    assert(play_quest(movie));
    assert(!skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEceFodBuilt,0,&event.anchor));
    assert(skyrim_ece_live_notify(&cpu,SkyrimEcePlayerScene,WORLDROOT,&call.anchor));
    assert(number(OUTPUT)>0.49f && number(OUTPUT)<=0.5f);
}

static void try_face(const uint8_t digest[32]) {
    face_scene();
    float base_position=number(OUTPUT);
    SkyrimEceChoice choice = {.kind = SKYRIM_ECE_IMPORTED, .index = 1};
    memcpy(choice.digest, digest, 32);
    FILE *file = fopen(slot, "rb");
    assert(file);
    char bytes[512];
    size_t n = fread(bytes, 1, sizeof bytes, file);
    assert(feof(file) && !fclose(file));
    assert(skyrim_ece_slot_face_preview(bytes, n, &choice.face) == SKYRIM_ECE_SLOT_OK);
    assert(skyrim_ece_live_notify(&cpu, SkyrimEceCommitSupportsFace, MENU, NULL));
    bool vertex = !strncmp(test,"face_vertex",11);
    choice.preview_vertices = vertex;
    choice.save_vertices = !strncmp(test,"face_vertex_save",16);
    if (choice.save_vertices) skyrim_vm_epoch_registered(0xB2000);
    enum SkyrimEceCommitEvent tick = vertex ? SkyrimEceCommitTickVertex : SkyrimEceCommitTickFace;
    assert(!notify(tick));
    SkyrimEceView v = skyrim_ece_request_snapshot(), selected;
    if (testing("face_race_wrong_plugin") || testing("face_race_wrong_winner")) {
        assert(!v.menu_open && !marked() && !stock);
        return;
    }
    assert(v.stock_face && v.menu_open);
    if (testing("face_draft") || testing("face_tamper")) {
        choice.draft_fields = 1u;
        choice.face.value[0] = -0.25f;
        if (testing("face_tamper")) choice.face.value[2] = -0.5f;
    }
    bool damaged_draft = testing("face_vertex_save_draft_mismatch");
    if (testing("face_vertex_save_draft") || damaged_draft) {
        choice.kind = SKYRIM_ECE_VERTEX_DRAFT;
        choice.index = 0;
        /* Distinct bytes that exist only in the editor. The guest must rehash these. */
        assert(n < sizeof bytes);
        bytes[n++] = '\n';
        assert(hash_bytes(bytes,n,choice.digest));
        if (damaged_draft) choice.digest[0] ^= 1;
        assert(skyrim_ece_request_apply_vertex_draft(&v,&choice,bytes,n));
        memset(bytes,0,n);
    } else {
        assert(skyrim_ece_request_select(&v, SKYRIM_ECE_LIVE_MENU, &choice, &selected));
        assert(skyrim_ece_request_confirm(&selected));
    }
    if (vertex) {
        assert(v.vertex_preview && notify(tick) && notify(SkyrimEceCommitVertexRequested));
        if (!testing("face_vertex_wrong_record")) {
            strcpy((char *)MEM+FACE_NAMES+0x3000,"NoseType33");
            put(RECORDS+123*36,FACE_NAMES+0x3000);
        }
        SkyrimEceVertexCommit request={.anchor=op,.apply=apply_test_record};
        assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitVertex,MENU,&request.anchor));
        assert(!stock && !held && !active && !tri_ref && !locked && !marked());
        SkyrimEceView seen=skyrim_ece_request_snapshot();
        if (damaged_draft) {
            assert(seen.status == SKYRIM_ECE_REFUSED && number(OUTPUT) == base_position && !quest_polls);
            return;
        }
        if (choice.save_vertices) {
            assert(seen.status==SKYRIM_ECE_VERTEX_SAVING && seen.vertex_preview);
            assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL) && quest_polls==1);
            if (testing("face_vertex_save_reset")) {
                skyrim_ece_live_retire(NULL,0);
                assert(!skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL));
                assert(quest_polls==1 && quest_cancels==1);
            } else if (testing("face_vertex_save_other_player")) {
                put(0x1B2E8E4,0);
                assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL));
                assert(quest_polls==1 && quest_cancels==1 && skyrim_ece_request_snapshot().status==SKYRIM_ECE_VERTEX_PREVIEWED);
            } else {
                assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitTaskQueue,0,NULL) && quest_polls==2);
                assert(!quest_cancels && skyrim_ece_request_snapshot().status==SKYRIM_ECE_VERTEX_SAVED);
            }
            return;
        }
        if (testing("face_vertex_wrong_record")) assert(seen.status==SKYRIM_ECE_REFUSED && seen.vertex_preview);
        else if (testing("face_vertex_no_write") || testing("face_vertex_failed_after_write")) {
            assert(seen.status==SKYRIM_ECE_REFUSED && !seen.quarantined && number(OUTPUT)==base_position);
            if (testing("face_vertex_failed_after_write")) assert(named_head_calls>=2);
        } else if (testing("face_vertex_cannot_verify"))
            assert(seen.status==SKYRIM_ECE_UNCONFIRMED && seen.quarantined && number(OUTPUT)==113.f);
        else {
            assert(seen.status==SKYRIM_ECE_VERTEX_PREVIEWED && seen.vertex_preview && number(OUTPUT)>0);
            float first=number(OUTPUT);
            assert(skyrim_ece_request_select(&seen,SKYRIM_ECE_LIVE_MENU,&choice,&selected));
            assert(skyrim_ece_request_confirm(&selected));
            assert(notify(tick) && notify(SkyrimEceCommitVertexRequested));
            request.anchor=op;
            assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitVertex,MENU,&request.anchor));
            assert(skyrim_ece_request_snapshot().status==SKYRIM_ECE_VERTEX_PREVIEWED && number(OUTPUT)==first);
            if (testing("face_vertex")) {
                FILE *alternate=fopen("profile/Documents/My Games/Skyrim/CME_save/_2_commonTriRaces.slot","rb");
                char data[512];
                size_t length=alternate?fread(data,1,sizeof data,alternate):0;
                assert(length && feof(alternate) && !fclose(alternate));
                choice.index=2;
                assert(hash_bytes(data,length,choice.digest) &&
                    skyrim_ece_slot_face_preview(data,length,&choice.face)==SKYRIM_ECE_SLOT_OK);
                seen=skyrim_ece_request_snapshot();
                assert(skyrim_ece_request_select(&seen,SKYRIM_ECE_LIVE_MENU,&choice,&selected));
                assert(skyrim_ece_request_confirm(&selected) && notify(tick) && notify(SkyrimEceCommitVertexRequested));
                request.anchor=op;
                assert(skyrim_ece_live_notify(&cpu,SkyrimEceCommitVertex,MENU,&request.anchor));
                assert(skyrim_ece_request_snapshot().status==SKYRIM_ECE_VERTEX_PREVIEWED &&
                    number(OUTPUT)>base_position+0.49f && number(OUTPUT)<=base_position+0.5f && first>number(OUTPUT));
            }
        }
        return;
    }
    if (testing("face_other_save")) {
        skyrim_ece_live_retire(NULL, v.scope.profile_generation);
        assert(!notify(SkyrimEceCommitTickFace) && !stock && !marked());
        assert(skyrim_ece_request_snapshot().scope.profile_generation != v.scope.profile_generation);
        return;
    }
    if (testing("face_missing_slider")) {
        put(face_row(0) + 0x14, 3);
        assert(!notify(SkyrimEceCommitTickFace) && !stock && !marked());
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_REFUSED);
        return;
    }
    if (testing("face_duplicate")) {
        put(face_row(2) + 0x120, 0);
        assert(!notify(SkyrimEceCommitTickFace) && !stock && !marked());
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_REFUSED);
        return;
    }
    assert(notify(SkyrimEceCommitTickFace) && op.index == row_index(1));
    assert(batch.fields == (unsigned)__builtin_popcount(choice.face.present));
    uint32_t before[SKYRIM_ECE_STOCK_FIELDS + 5];
    memcpy(before, MEM + MORPHS, sizeof before);
    if (testing("face_tamper") || testing("face_racemenu_mismatch_male") || !strncmp(test,"face_race_wrong_",16)) {
        assert(!notify(SkyrimEceCommitDispatch) && !stock && !marked());
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_REFUSED);
        return;
    }
    if (testing("face_partial")) {
        assert(!notify(SkyrimEceCommitDispatch) && stock == 2 && marked());
        assert(skyrim_ece_request_snapshot().quarantined && ece_nose_edit_must_discard());
        assert(batch.fields > 2 && get(MORPHS + 4 * batch.edit[2].field) == before[batch.edit[2].field]);
        return;
    }
    assert(notify(SkyrimEceCommitDispatch) && stock == batch.fields && marked());
    float expected = 0.0f;
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        if (choice.face.present & (1u << i)) {
            assert(number(MORPHS + 4*i) == choice.face.value[i]);
        } else {
            assert(get(MORPHS + 4*i) == before[i]);
        }
        assert(get(face_row(i) + 0x12C) == get(MORPHS + 4*i));
        expected += fabsf(number(MORPHS + 4*i));
    }
    for (unsigned i = SKYRIM_ECE_STOCK_FIELDS; i < SKYRIM_ECE_STOCK_FIELDS + 5; ++i)
        assert(get(MORPHS + 4 * i) == before[i]);
    assert(number(OUTPUT) == expected && !get(CPU_XYZ));
    assert(notify(SkyrimEceCommitCurrent) && notify(SkyrimEceCommitUI) && notify(SkyrimEceCommitMark) &&
           notify(SkyrimEceCommitActor) && notify(SkyrimEceCommitEnd));
    assert(!marked() && !ece_nose_edit_must_discard() && skyrim_ece_request_snapshot().status == SKYRIM_ECE_APPLIED);
}

int main(int argc, char **argv) {
    if (argc == 3 && (!strcmp(argv[1], "--copy-jslot") || !strcmp(argv[1], "--copy-male-jslot"))) {
        char json[4096], copy[SKYRIM_ECE_NORD_SLOT_CAPACITY];
        size_t size = fread(json, 1, sizeof json, stdin), length;
        assert(feof(stdin) && size);
        SkyrimRaceMenuPreset selected;
        assert(skyrim_racemenu_preset_parse(json, size, &selected) == SKYRIM_RACEMENU_PRESET_OK);
        bool female = strcmp(argv[1], "--copy-male-jslot") != 0;
        assert(skyrim_ece_slot_from_stock((uint32_t)strtoul(argv[2], NULL, 10), female, selected.morphs, SKYRIM_ECE_STOCK_FIELDS,
                                               copy, sizeof copy, &length) == SKYRIM_ECE_SLOT_OK);
        FILE *staged = fopen("fixture-stage", "wbx");
        assert(staged && fwrite(copy, 1, length, staged) == length && !fclose(staged));
        int directory = open("profile", O_RDONLY | O_DIRECTORY);
        unsigned slot_number = 0;
        assert(directory >= 0 && !skyrim_mod_publish_ece_copy(directory, "fixture-stage", &slot_number));
        assert(slot_number == 1 && !close(directory));
        assert(!unlink("fixture-stage"));
        return 0;
    }
    assert(argc == 7);
    python = argv[1]; test = argv[2];
    if (eye_case()) {AUX_VERTICES=176; AUX_RECORDS=38;}
    uint8_t digest[32];
    assert(strlen(argv[3]) == 64);
    for (unsigned i = 0; i < 32; ++i) assert(sscanf(argv[3] + 2*i, "%2hhx", &digest[i]) == 1);

    /* Ordinary launch, before any directory, menu or CPU is bound. */
    assert(!notify(SkyrimEceCommitTick) && !skyrim_ece_live_enable());
    skyrim_ece_live_retire(NULL, 0);
    assert(!skyrim_ece_request_snapshot().enabled);
    int p = open("profile", O_DIRECTORY | O_RDONLY), d = open("Data", O_DIRECTORY | O_RDONLY);
    assert(p >= 0 && d >= 0 && !skyrim_ece_live_configure(profile, p, d, NULL));
    if (testing("existing")) {
        assert(!skyrim_ece_live_configure(profile, p, d, hash_bytes) && !skyrim_ece_live_enable());
        assert(marked() && !stock);
        close(p); close(d);
        return 0;
    }
    assert(skyrim_ece_live_configure(profile, p, d, hash_bytes));
    close(p); close(d); /* The bridge must have duplicated the descriptors. */
    assert(!notify(SkyrimEceCommitTick) && !skyrim_ece_request_snapshot().enabled);
    assert(skyrim_ece_live_enable() && !skyrim_ece_live_enable());
    MEM = calloc(1, LIMIT);
    assert(MEM);
    scene();
    menu_checks();
    if (strstr(test,"_male")) {
        VERTICES = 898; COUNT = 134;
        scene();
        put(MENU+0xf4,0); put(MENU+0xc0,ROW); put(MENU+0xc8,1);
        put(MENU+0xcc,0); put(MENU+0xd4,0); MEM[BASE+0x24] = 0;
        strcpy((char *)MEM+PATH,"actors/character/character assets/maleheadcustomizations.tri");
        strcpy((char *)MEM+PATH+128,"Actors/Character/Character Assets/MaleHead.nif");
    }
    if (!strncmp(test, "face_race_", 10) || !strncmp(test,"world_named",11) ||
        testing("face_racemenu_copy_male") || testing("face_racemenu_mismatch_male")) {
        put(RACE+0xc, (uint32_t)strtoul(argv[5], NULL, 10));
        put(PART+0xc, (uint32_t)strtoul(argv[6], NULL, 10));
        uint32_t index = get(RACE+0xc)>>24;
        if (index && index<255) {
            enum { HANDLER=0xc0000, FILE_ROW=0xc1000 };
            put(CLASSIC_DATA_HANDLER,HANDLER); put(HANDLER+CLASSIC_LOADED_COUNT,index+1);
            put(HANDLER+CLASSIC_LOADED_MODS+4*index,FILE_ROW);
            MEM[FILE_ROW+CLASSIC_FILE_INDEX] = (uint8_t)index;
            strcpy((char *)MEM+FILE_ROW+CLASSIC_FILE_NAME,testing("face_race_wrong_plugin")?"Other.esp":"EnhancedCharacterEdit.esp");
            strcpy((char *)MEM+PATH+128,VERTICES==996?"Actors/Character/ygNord/femalehead.nif":"Actors/Character/ygNord/malehead.nif");
        }
        if (testing("face_race_wrong_path")) strcpy((char *)MEM+PATH+128, "actors/alternate.nif");
    }
    if (!strncmp(test,"world_named",11)) {
        try_named();
    } else if (testing("world")) {
        try_world();
    } else if (face_test()) {
        try_face(digest);
    } else if (testing("other_profile")) {
        const uint8_t other[16] = {1};
        assert(skyrim_ece_request_bind(other) && !notify(SkyrimEceCommitTick));
        assert(!skyrim_ece_request_snapshot().menu_open && !hashes && !stock);
    } else {
        if (testing("unchanged")) { put(SLIDER + 0x12C, CHOSEN); put(MORPHS + 4, CHOSEN); }
        claim(digest);
        if (!strcmp(argv[4], "before")) before_dispatch();
        else after_dispatch();
    }
    free(MEM);
    return 0;
}
