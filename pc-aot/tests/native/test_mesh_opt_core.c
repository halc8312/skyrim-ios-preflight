/* SPDX-License-Identifier: GPL-3.0-only */
#include "mesh_opt_core.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

static uint32_t rng_state = 12345;
static uint32_t rnd(void) { rng_state = rng_state * 1664525u + 1013904223u; return rng_state >> 8; }

/* A w x h grid of quads, two triangles each, indices in row order. */
static size_t make_grid(uint16_t *t, unsigned w, unsigned h) {
    size_t n = 0;
    for (unsigned y = 0; y + 1 < h; ++y)
        for (unsigned x = 0; x + 1 < w; ++x) {
            const uint16_t a = (uint16_t)(y * w + x), b = (uint16_t)(a + 1), c = (uint16_t)(a + w), d = (uint16_t)(c + 1);
            t[3 * n] = a; t[3 * n + 1] = c; t[3 * n + 2] = b; ++n;
            t[3 * n] = b; t[3 * n + 1] = c; t[3 * n + 2] = d; ++n;
        }
    return n;
}

static void shuffle(uint16_t *t, size_t n) {
    for (size_t i = n; i > 1; --i) {
        const size_t j = rnd() % i;
        for (int k = 0; k < 3; ++k) { const uint16_t x = t[3 * (i - 1) + k]; t[3 * (i - 1) + k] = t[3 * j + k]; t[3 * j + k] = x; }
    }
}

static int cmp3(const void *a, const void *b) {
    const uint16_t *x = a, *y = b;
    for (int k = 0; k < 3; ++k) if (x[k] != y[k]) return x[k] < y[k] ? -1 : 1;
    return 0;
}

/* Same ordered triples, any order. */
static int is_permutation(const uint16_t *a, const uint16_t *b, size_t n) {
    uint16_t *x = malloc(n * 6), *y = malloc(n * 6);
    memcpy(x, a, n * 6); memcpy(y, b, n * 6);
    qsort(x, n, 6, cmp3); qsort(y, n, 6, cmp3);
    const int same = memcmp(x, y, n * 6) == 0;
    free(x); free(y);
    return same;
}

static void test_disconnected_score_and_ties(void) {
    static const uint16_t input[][3] = {
        {0,1,2}, {10,11,12}, {2,1,3}, {3,3,4}, {20,21,22}, {11,12,13},
        {24,25,26}, {4,3,5}, {10,13,14}, {5,4,6}, {25,26,27}
    };
    /* Order produced by the exhaustive score search, including its ties. */
    static const unsigned expected[] = {4,0,2,3,7,9,6,10,8,1,5};
    uint16_t out[sizeof input / sizeof(uint16_t)];
    memcpy(out, input, sizeof input);
    CHECK(skyrim_meshopt_reorder(out, sizeof input / sizeof input[0], 28) == 0);
    for (size_t i = 0; i < sizeof expected / sizeof expected[0]; ++i)
        CHECK(!memcmp(out + 3 * i, input[expected[i]], sizeof input[0]));

    enum { islands = 4096 };
    static uint16_t isolated[3 * islands];
    for (size_t i = 0; i < 3 * islands; ++i) isolated[i] = (uint16_t)i;
    CHECK(skyrim_meshopt_reorder(isolated, islands, 3 * islands) == 0);
    for (size_t i = 0; i < 3 * islands; ++i) CHECK(isolated[i] == i);
}

static void test_grid_and_shuffle(void) {
    enum { W = 40, H = 40 };
    static uint16_t base[W * H * 6], tri[W * H * 6], copy[W * H * 6];
    const size_t n = make_grid(base, W, H);
    const double natural = skyrim_meshopt_acmr(base, n, W * H, 16);
    memcpy(tri, base, n * 6);
    shuffle(tri, n);
    memcpy(copy, tri, n * 6);
    const double shuffled = skyrim_meshopt_acmr(tri, n, W * H, 16);
    CHECK(shuffled > 2.0);                                         /* a random order is bad */
    CHECK(skyrim_meshopt_reorder(tri, n, W * H) == 0);
    CHECK(is_permutation(copy, tri, n));                           /* nothing lost, nothing added, winding kept */
    const double after = skyrim_meshopt_acmr(tri, n, W * H, 16);
    CHECK(after < shuffled * 0.5);
    CHECK(after < natural * 1.25);                                 /* about as good as the natural row order */
    printf("grid: natural %.3f shuffled %.3f reordered %.3f\n", natural, shuffled, after);
    /* deterministic: the same input gives the same output */
    static uint16_t again[W * H * 6];
    memcpy(again, copy, n * 6);
    CHECK(skyrim_meshopt_reorder(again, n, W * H) == 0);
    CHECK(memcmp(again, tri, n * 6) == 0);
}

static void test_random_meshes(void) {
    for (int round = 0; round < 60; ++round) {
        const size_t nv = 3 + rnd() % 400, n = 1 + rnd() % 900;
        uint16_t *t = malloc(n * 6), *c = malloc(n * 6);
        for (size_t i = 0; i < n * 3; ++i) t[i] = (uint16_t)(rnd() % nv);     /* repeated and degenerate triangles included */
        memcpy(c, t, n * 6);
        CHECK(skyrim_meshopt_reorder(t, n, nv) == 0);
        CHECK(is_permutation(c, t, n));
        free(t); free(c);
    }
    /* a mesh with several separate islands */
    uint16_t t[3 * 30], c[3 * 30];
    for (int i = 0; i < 30; ++i) { t[3 * i] = (uint16_t)(3 * i); t[3 * i + 1] = (uint16_t)(3 * i + 1); t[3 * i + 2] = (uint16_t)(3 * i + 2); }
    memcpy(c, t, sizeof t);
    CHECK(skyrim_meshopt_reorder(t, 30, 90) == 0);
    CHECK(is_permutation(c, t, 30));
}

static void test_invalid_input(void) {
    uint16_t t[6] = {0, 1, 2, 3, 4, 9};
    uint16_t keep[6];
    memcpy(keep, t, sizeof t);
    CHECK(skyrim_meshopt_reorder(t, 2, 9) < 0);                    /* index 9 is outside 9 vertices */
    CHECK(memcmp(t, keep, sizeof t) == 0);                         /* untouched */
    CHECK(skyrim_meshopt_reorder(NULL, 2, 9) < 0);
    CHECK(skyrim_meshopt_reorder(t, 2, 0) < 0);
    CHECK(skyrim_meshopt_reorder(t, 70000, 9) < 0);
    CHECK(skyrim_meshopt_reorder(t, 0, 9) == 0);                   /* nothing to do */
    CHECK(skyrim_meshopt_acmr(NULL, 3, 9, 16) == 0.0);
    CHECK(skyrim_meshopt_acmr(t, 2, 10, 0) == 0.0);
}

static void test_nif_rejects_garbage(void) {
    uint8_t junk[200];
    memset(junk, 7, sizeof junk);
    SkyrimMeshoptStats st;
    CHECK(skyrim_meshopt_nif(junk, sizeof junk, 7, &st) < 0);
    CHECK(skyrim_meshopt_nif(NULL, 0, 7, &st) < 0);
    CHECK(skyrim_meshopt_nif(junk, 10, 7, NULL) < 0);
    /* a header cut short at every length must never read past the end (run under ASan) */
    static const char head[] = "Gamebryo File Format, Version 20.2.0.7\n\x07\x00\x02\x14\x01\x0c\x00\x00\x00\x02\x00\x00\x00\x53\x00\x00\x00";
    for (size_t len = 0; len < sizeof head; ++len) {
        uint8_t *b = malloc(len ? len : 1);
        memcpy(b, head, len);
        (void)skyrim_meshopt_nif(b, len, 7, &st);
        free(b);
    }
}

enum { PARALLEL_WORKERS = 4, PARALLEL_GRID = 16 };
static atomic_uint workers_ready;
static atomic_bool start_parallel;

static void *reorder_on_worker(void *data) {
    uint16_t *tris = data;
    const size_t count = make_grid(tris, PARALLEL_GRID, PARALLEL_GRID);
    atomic_fetch_add_explicit(&workers_ready, 1, memory_order_release);
    while (!atomic_load_explicit(&start_parallel, memory_order_acquire)) sched_yield();
    CHECK(skyrim_meshopt_reorder(tris, count, PARALLEL_GRID * PARALLEL_GRID) == 0);
    return NULL;
}

static void test_parallel_first_reorder(void) {
    pthread_t workers[PARALLEL_WORKERS];
    uint16_t tris[PARALLEL_WORKERS][PARALLEL_GRID * PARALLEL_GRID * 6];
    for (size_t i = 0; i < PARALLEL_WORKERS; ++i)
        CHECK(pthread_create(&workers[i], NULL, reorder_on_worker, tris[i]) == 0);
    while (atomic_load_explicit(&workers_ready, memory_order_acquire) != PARALLEL_WORKERS) sched_yield();
    atomic_store_explicit(&start_parallel, 1, memory_order_release);
    for (size_t i = 0; i < PARALLEL_WORKERS; ++i) CHECK(pthread_join(workers[i], NULL) == 0);
    size_t bytes = (PARALLEL_GRID - 1) * (PARALLEL_GRID - 1) * 6 * sizeof(uint16_t);
    for (size_t i = 1; i < PARALLEL_WORKERS; ++i) CHECK(memcmp(tris[0], tris[i], bytes) == 0);
}

int main(void) {
    test_parallel_first_reorder();
    test_disconnected_score_and_ties();
    test_grid_and_shuffle();
    test_random_meshes();
    test_invalid_input();
    test_nif_rejects_garbage();
    puts("mesh_opt_core=PASS");
    return 0;
}
