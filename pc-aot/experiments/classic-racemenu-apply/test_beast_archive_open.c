/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#include "bsa_classic.h"
#include "mod_plugins.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
extern unsigned char *SHA256(const unsigned char *, size_t, unsigned char *);
#endif

static int profile_fd, backing_fd;
static bool change_during_hash;
static bool digest(const void *data, size_t size, uint8_t out[32]) {
    if (change_during_hash) assert(pwrite(backing_fd, "!", 1, 0) == 1);
#ifdef __APPLE__
    return size <= UINT32_MAX && CC_SHA256(data, (CC_LONG)size, out) != NULL;
#else
    return SHA256(data, size, out) != NULL;
#endif
}

#ifdef ECE_TEST_OWNED_ARCHIVE_OPEN
#include "ece_nose_witness.h"
#include "funcs_exe.h"
#include "lift_prelude.h"
enum { STREAM = 0x18000, BACKING = 0x19000, DEVICE = 0x1a000, VTABLE = 0x1b000, STACK = 0x80000,
       CACHE = BACKING + 0x20, BUFFER = 0x20000, CAPACITY = 4096 };
uint8_t *MEM;
static uint32_t read_offset, packed_size;
static int observed_fd = -1, raw_fd;
static uint32_t file_position, filled_from, filled_bytes, fills, copies;

/* The original member Open, buffered read, refill and range lookup run.
 * The fixture supplies the single backing object's raw file and lock ABI. */
void f_A3B430(CPU *c) {
    assert(c->r[1] == STREAM);
    M32(M32(c->r[4]+4)) = BACKING;
    c->r[4] += 8;
}
void f_A3AA60(CPU *c) {
    assert(c->r[1] == STREAM && M32(M32(c->r[4]+4)) == BACKING);
    c->r[0] = 0; c->r[4] += 8;
}
void f_406800(CPU *c) { assert(c->r[1] == BACKING+4); c->r[4] += 4; }
void f_F52317(CPU *c) {
    uint32_t sp = c->r[4];
    uint32_t dst = M32(sp+4), src = M32(sp+12), count = M32(sp+16);
    assert(M32(sp) == 0xA3CE98 && dst >= STACK - 256 && dst < STACK &&
           M32(sp+8) == 4 && count == 4 && src >= BUFFER && filled_bytes >= count &&
           src - BUFFER <= filled_bytes - count);
    read_offset = filled_from + (src - BUFFER);
    memcpy(MEM + dst, MEM + src, count);
    ++copies;
    c->r[0] = 0;
    c->r[4] += 4; /* cdecl memcpy_s */
}
void f_A3CCA0(CPU *c) { (void)c; abort(); } /* Headers in the fixture fit in one block. */
void f_A3A7D0(CPU *c) {
    assert(c->r[1] == STREAM && M32(c->r[4]+4)==packed_size-4);
    c->r[0] = 0; c->r[4] += 16;
}
void f_A47EF0(CPU *c) { (void)c; abort(); }
void f_A3E1E0(CPU *c) { (void)c; abort(); }
void f_A487B0(CPU *c) { (void)c; abort(); }
void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    if (target == 1) {
        assert(c->r[1] == DEVICE);
        c->r[0] = 0; c->r[4] += 4;
    } else if (target == 2) {
        assert(M32(c->r[4]+4) == BACKING);
        c->r[0] = 1; c->r[4] += 8;
    } else if (target == 3) {
        uint32_t sp = c->r[4], amount = M32(sp+8), out = M32(sp+16);
        assert(c->r[1] == DEVICE && M32(sp) == 0xAC6CF6 && M32(sp+4) == BUFFER &&
               amount == CAPACITY && !M32(sp+12));
        if (observed_fd >= 0) close(observed_fd);
        observed_fd = dup(raw_fd);
        assert(observed_fd >= 0);
        ssize_t n = pread(observed_fd, MEM + BUFFER, amount, file_position);
        assert(n > 0 && n <= amount);
        filled_from = file_position;
        filled_bytes = (uint32_t)n;
        file_position += filled_bytes;
        M32(out) = filled_bytes;
        M32(out+4) = 0;
        ++fills;
        c->r[0] = 0; c->r[4] += 20;
    } else if (target == 4) {
        uint32_t sp = c->r[4], out = M32(sp+16);
        assert(c->r[1] == DEVICE && M32(sp) == 0xAC6CBA && M32(sp+12) == 1);
        int64_t next = (int64_t)file_position + (int32_t)M32(sp+4);
        assert(next >= 0 && next <= UINT32_MAX && M32(sp+8) == (M32(sp+4) >> 31 ? UINT32_MAX : 0));
        M32(out) = file_position = (uint32_t)next;
        M32(out+4) = 0;
        c->r[0] = 0; c->r[4] += 20;
    } else abort();
}

static bool fixed_open(uint32_t start, uint32_t stored, uint32_t *offset, uint32_t *size) {
    const uint32_t previous_copies = copies;
    M32(STREAM) = 0x110cbe4;
    M32(STREAM+4) = packed_size = stored;
    M32(STREAM+0x10) = start;
    M32(STREAM+0x14) = 0;  /* Open, not the fixture, must establish the cursor. */
    M32(BACKING+0x10) = DEVICE;
    M32(DEVICE) = VTABLE; M32(VTABLE+0x28) = 1; M32(0x106B154) = 2;
    CPU cpu = {0}; cpu.r[1] = STREAM; cpu.r[4] = STACK;
    f_A3B950(&cpu);
    bool ok = !cpu.r[0] && cpu.r[4]==STACK+4 && copies == previous_copies+1 && observed_fd >= 0 &&
              read_offset==M32(STREAM+0x10) && M32(STREAM+0x14)==read_offset+4;
    *offset = read_offset; *size = M32(STREAM+4);
    return ok;
}
#endif

int main(int argc, char **argv) {
    assert(argc == 9 || argc == 11);
    uint32_t offset = strtoul(argv[4], NULL, 0), size = strtoul(argv[5], NULL, 0);
    bool compressed = !strcmp(argv[6], "compressed");
    uint8_t expected[32];
    assert(strlen(argv[7]) == 64);
    for (unsigned i=0; i<32; ++i) assert(sscanf(argv[7]+2*i, "%2hhx", &expected[i])==1);
    change_during_hash = !strcmp(argv[8], "mutate");
    /* Resolve the expected carrier using the normal profile's case-aware
     * lookup. An ambiguous name must not select an arbitrary archive. */
    char *directory = strdup(argv[1]);
    assert(directory);
    char *leaf = strrchr(directory, '/');
    assert(leaf && leaf != directory);
    *leaf++ = '\0';
    char resolved[4096];
    int found = skyrim_plugin_lookup_child_path(directory, leaf, resolved, sizeof resolved);
    free(directory);
    if (found != 1) { puts("refused"); return 0; }
    profile_fd = open(resolved, O_RDONLY | O_NOFOLLOW);
    backing_fd = open(argv[2], change_during_hash ? O_RDWR : O_RDONLY);
    assert(profile_fd >= 0 && backing_fd >= 0);
    assert(lseek(backing_fd, 7, SEEK_SET)==7);
    bool ok = true;
#ifdef ECE_TEST_OWNED_ARCHIVE_OPEN
    if (!strcmp(argv[8], "open") || !strcmp(argv[8], "layout") || argc == 11) {
        MEM = calloc(1, 0x1070000);
        assert(MEM);
        M32(CACHE) = DEVICE;
        M32(CACHE + 0x20) = CAPACITY;
        M32(CACHE + 0x24) = BUFFER;
        M32(VTABLE + 0x18) = 3;
        M32(VTABLE + 0x20) = 4;
        raw_fd = backing_fd;
        if (argc == 11) {
            uint32_t prime = strtoul(argv[9], NULL, 0), stored = strtoul(argv[10], NULL, 0);
            uint32_t first_at, first_size;
            assert(fixed_open(prime, stored, &first_at, &first_size) && fills == 1 && first_at == prime);
            if (!strcmp(argv[8], "lost")) { close(observed_fd); observed_fd = -1; }
            if (!strcmp(argv[8], "switch")) raw_fd = profile_fd;
        }
        ok = compressed && fixed_open(offset, size, &offset, &size);
        assert(fills == (!strcmp(argv[8], "refill") ? 2u : 1u));
        if (!strcmp(argv[8], "layout")) {
            assert(ok);
            enum EceArgonianMember layout = ece_argonian_member_layout(M32(STREAM+0x10),
                                                                      M32(STREAM+0x14), M32(STREAM+4));
            puts(layout == MatchingLayout ? "matches" : layout == DifferentLayout ? "different" : "unknown");
        }
        free(MEM);
    }
#endif
    int source = backing_fd;
#ifdef ECE_TEST_OWNED_ARCHIVE_OPEN
    if (copies) source = observed_fd;
#endif
    if (ok) ok = skyrim_bsa_matches_open_member(profile_fd, source, argv[3], offset, size, compressed,
                               64u << 20, 2u << 20, expected, digest);
    assert(lseek(backing_fd, 0, SEEK_CUR)==7);
#ifdef ECE_TEST_OWNED_ARCHIVE_OPEN
    if (observed_fd >= 0) close(observed_fd);
#endif
    close(backing_fd); close(profile_fd);
    puts(ok ? "matched" : "refused");
    return 0;
}
