/* SPDX-License-Identifier: GPL-3.0-only */
#include "x86.h"
#include "bench_entries.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { DATA = 256, STRIDE = 40, ITEMS = 256, STACK = 12288, BYTES = 16384, PAIRS = 24 };
typedef void (*Work)(CPU *);
static Work cases[2][2] = {{off_weighted, on_weighted}, {off_choose, on_choose}};
typedef struct { CPU cpu; uint8_t mem[BYTES]; } State;
uint8_t *MEM;
static State start, state[2];

static void init(unsigned seed, unsigned top) {
    uint32_t rng = seed + 1;
    memset(&start, 0, sizeof(start));
    start.cpu.top = top;
    start.cpu.fpu_cw = 0x37f;
    start.cpu.fpu_tag = 0xffff;
    for (unsigned i = 0; i < 8; ++i) start.cpu.st[i] = (double)i + 0.25;
    for (unsigned i = 0; i < ITEMS; ++i) {
        double row[5] = {0};
        for (unsigned j = 0; j < 4; ++j) {
            rng = rng * 1664525u + 1013904223u;
            row[j] = ((int)(rng >> 20) - 2048) / 64.0;
        }
        memcpy(start.mem + DATA + i * STRIDE, row, sizeof(row));
    }
}

static uint64_t nanos(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) abort();
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

static uint64_t sample(unsigned kind, unsigned route, unsigned count, unsigned repeats) {
    State *s = &state[route];
    memcpy(s, &start, sizeof(*s));
    MEM = s->mem;
    Work fn = cases[kind][route];
    uint64_t before = nanos();
    for (unsigned i = 0; i < repeats; ++i) {
        s->cpu.r[1] = count;
        s->cpu.r[2] = DATA;
        s->cpu.r[4] = STACK;
        fn(&s->cpu);
    }
    return nanos() - before;
}

static void verify(unsigned kind, unsigned count) {
    assert(!memcmp(&state[0], &state[1], sizeof(State)));
    const CPU *c = &state[0].cpu;
    assert(c->top == start.cpu.top && c->r[1] == 0 && c->r[2] == DATA + count * STRIDE && c->r[4] == STACK + 4);
    for (unsigned i = 0; i < ITEMS; ++i) {
        double src[5], actual[5];
        memcpy(src, start.mem + DATA + i * STRIDE, STRIDE);
        memcpy(actual, state[0].mem + DATA + i * STRIDE, STRIDE);
        if (i < count)
            src[4] = kind == 0 ? src[0]*src[1] + src[2]*src[3] :
                     ((count-i) & 1u) ? src[0]+src[1] : src[0]-src[2];
        assert(!memcmp(src, actual, STRIDE));
    }
}

int main(void) {
    const unsigned lengths[] = {1, 2, 7, ITEMS};
    for (unsigned kind = 0; kind < 2; ++kind)
        for (unsigned top = 0; top < 8; ++top)
            for (unsigned seed = 0; seed < 8; ++seed)
                for (unsigned k = 0; k < sizeof lengths / sizeof *lengths; ++k) {
                    init(seed, top);
                    sample(kind, 0, lengths[k], 1);
                    sample(kind, 1, lengths[k], 1);
                    verify(kind, lengths[k]);
                }
    /* Both routes are warm before timing. Fix each workload size before any
     * recorded pair, with at least 25 ms on the faster route. */
    unsigned repeats[2] = {256, 256};
    init(24, 3);
    for (unsigned kind = 0; kind < 2; ++kind) {
        for (;;) {
            uint64_t off = sample(kind, 0, ITEMS, repeats[kind]);
            uint64_t on = sample(kind, 1, ITEMS, repeats[kind]);
            verify(kind, ITEMS);
            if (off >= 25000000 && on >= 25000000) break;
            assert(repeats[kind] < (1u << 23));
            repeats[kind] *= 2;
        }
    }
    for (unsigned p = 0; p < PAIRS; ++p) {
        for (unsigned k = 0; k < 2; ++k) {
            unsigned kind = k ^ (p & 1u), first = ((p / 2) ^ kind ^ p) & 1u;
            uint64_t t[2];
            init(p, p % 8);
            t[first] = sample(kind, first, ITEMS, repeats[kind]);
            t[first ^ 1] = sample(kind, first ^ 1, ITEMS, repeats[kind]);
            verify(kind, ITEMS);
            printf("%u %u %u %u %" PRIu64 " %" PRIu64 "\n", kind, p, first, ITEMS*repeats[kind], t[0], t[1]);
        }
    }
    return 0;
}
