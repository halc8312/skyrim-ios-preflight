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
#include "funcs_exe.h"
#include "lift_prelude.h"
enum { STREAM = 0x18000, BACKING = 0x19000, DEVICE = 0x1a000, VTABLE = 0x1b000, STACK = 0x80000 };
uint8_t *MEM;
static uint32_t read_offset, packed_size;
static int observed_fd = -1;

/* Isolate the fixed ArchiveStream::Open from the FS/locking services. At its
 * actual four-byte read boundary use the same held FD later checked by the
 * matcher. This is a hosted backend, not an iOS ReadFile observation. */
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
void f_A3CDD0(CPU *c) {
    uint32_t sp = c->r[4];
    assert(c->r[1] == BACKING+0x20 && !M32(sp+12) && M32(sp+16)==4 && !M32(sp+20));
    read_offset = M32(sp+8);
    observed_fd = backing_fd;
    ssize_t n = pread(observed_fd, MEM+M32(sp+4), 4, read_offset);
    M32(M32(sp+24)) = n == 4 ? 4 : 0;
    M32(M32(sp+24)+4) = 0;
    c->r[0] = n == 4 ? 0 : 1;
    c->r[4] += 28;
}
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
    } else abort();
}

static bool fixed_open(uint32_t start, uint32_t stored, uint32_t *offset, uint32_t *size) {
    MEM = calloc(1, 0x1070000); assert(MEM);
    M32(STREAM) = 0x110cbe4;
    M32(STREAM+4) = packed_size = stored;
    M32(STREAM+0x10) = start;
    M32(STREAM+0x14) = 0;  /* Open, not the fixture, must establish the cursor. */
    M32(BACKING+0x10) = DEVICE;
    M32(DEVICE) = VTABLE; M32(VTABLE+0x28) = 1; M32(0x106B154) = 2;
    CPU cpu = {0}; cpu.r[1] = STREAM; cpu.r[4] = STACK;
    f_A3B950(&cpu);
    bool ok = !cpu.r[0] && cpu.r[4]==STACK+4 && observed_fd==backing_fd &&
              read_offset==M32(STREAM+0x10) && M32(STREAM+0x14)==read_offset+4;
    *offset = read_offset; *size = M32(STREAM+4);
    free(MEM); MEM = NULL;
    return ok;
}
#endif

int main(int argc, char **argv) {
    assert(argc == 9);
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
    if (!strcmp(argv[8], "open")) ok = compressed && fixed_open(offset, size, &offset, &size);
#endif
    if (ok) ok = skyrim_bsa_matches_open_member(profile_fd, backing_fd, argv[3], offset, size, compressed,
                               64u << 20, 2u << 20, expected, digest);
    assert(lseek(backing_fd, 0, SEEK_CUR)==7);
    close(backing_fd); close(profile_fd);
    puts(ok ? "matched" : "refused");
    return 0;
}
