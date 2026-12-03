/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_stock_pairs.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

enum { BASE = 0x10000, EXTENT = 0x14000, OPTIONS = 0x12593A8, N = SKYRIM_ECE_COMMIT_FIELDS };
static uint8_t mem[EXTENT], static_options[N * 12];
static uint32_t bad;

static bool read_map(void *unused, uint32_t address, void *out, size_t size) {
    (void)unused;
    if (bad && address <= bad && bad - address < size) return false;
    if (address >= OPTIONS && (uint64_t)(address - OPTIONS) + size <= sizeof static_options)
        memcpy(out, static_options + (address - OPTIONS), size);
    else if (address >= BASE && (uint64_t)(address - BASE) + size <= sizeof mem)
        memcpy(out, mem + (address - BASE), size);
    else return false;
    return true;
}

static uint32_t number(void) {
    uint32_t n;
    assert(fread(&n, sizeof n, 1, stdin) == 1);
    return n;
}

int main(void) {
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) >= 0);
    assert(_setmode(_fileno(stdout), _O_BINARY) >= 0);
#endif
    unsigned count = number();
    EceTriLease lease = {0};
    lease.source.generation = number();
    lease.source.vertices = number();
    lease.source.records = number();
    lease.part.vertices = number();
    lease.entry = number();
    lease.tri = number();
    lease.down = number();
    lease.up = number();
    bad = number();
    assert(count <= N+1);
    SkyrimEceCommitField edit[N+1] = {0};
    for (unsigned i = 0; i < count; ++i) {
        edit[i].field = number();
        edit[i].index = number();
    }
    assert(fread(static_options, sizeof static_options, 1, stdin) == 1);
    assert(fread(mem, sizeof mem, 1, stdin) == 1 && fgetc(stdin) == EOF);
    EceStockPair pairs[N], original_pairs[N];
    EceSignedRecord out[N][2], original_out[N][2];
    memset(pairs, 0x5a, sizeof pairs);
    memcpy(original_pairs, pairs, sizeof pairs);
    memset(out, 0x5a, sizeof out);
    memcpy(original_out, out, sizeof out);
    if (!ece_stock_pairs_read(read_map, NULL, edit, count, pairs)) {
        assert(!memcmp(original_pairs, pairs, sizeof pairs));
        putchar(1);
        return 0;
    }
    assert(!memcmp(pairs + count, original_pairs + count, (N-count)*sizeof *pairs));
    for (unsigned i = 0; i < count; ++i) assert(pairs[i].field == edit[i].field);
    if (!ece_stock_part_records(read_map, NULL, &lease, pairs, count, out)) {
        assert(!memcmp(original_out, out, sizeof out));
        putchar(2);
        return 0;
    }
    assert(!memcmp(out+count, original_out+count, (N-count)*sizeof *out));
    putchar(0);
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned s = 0; s < 2; ++s) {
            assert(out[i][s].state == (out[i][s].address ? ECE_SIGN_PRESENT : ECE_SIGN_VERIFIED_ABSENT));
            assert(fwrite(&out[i][s].address, 4, 1, stdout) == 1);
        }
    }
    return 0;
}
