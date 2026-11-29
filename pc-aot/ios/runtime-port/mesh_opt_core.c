/* SPDX-License-Identifier: GPL-3.0-only */
#include "mesh_opt_core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CACHE 32            /* modelled cache size of the ordering heuristic (Forsyth) */
#define MAX_VALENCE_TABLE 64

/* ---- triangle order ---------------------------------------------------------------------- */

static float cache_score_table[CACHE];
static float valence_score_table[MAX_VALENCE_TABLE];
static int tables_ready;

static void make_tables(void) {
    if (tables_ready) return;
    for (int i = 0; i < CACHE; ++i) {
        if (i < 3) cache_score_table[i] = 0.75f;
        else cache_score_table[i] = (float)pow(1.0 - (double)(i - 3) / (double)(CACHE - 3), 1.5);
    }
    for (int i = 0; i < MAX_VALENCE_TABLE; ++i)
        valence_score_table[i] = i ? (float)(2.0 * pow((double)i, -0.5)) : 0.0f;
    tables_ready = 1;
}

static float vertex_score(int cache_pos, int active) {
    if (active <= 0) return -1.0f;
    float s = cache_pos >= 0 ? cache_score_table[cache_pos] : 0.0f;
    s += active < MAX_VALENCE_TABLE ? valence_score_table[active] : (float)(2.0 * pow((double)active, -0.5));
    return s;
}

double skyrim_meshopt_acmr(const uint16_t *tris, size_t n, size_t nv, unsigned cache) {
    if (!tris || n == 0 || nv == 0 || cache == 0) return 0.0;
    int64_t *stamp = malloc((nv + 1) * sizeof *stamp);
    if (!stamp) return 0.0;
    for (size_t i = 0; i <= nv; ++i) stamp[i] = -((int64_t)1 << 40);
    int64_t t = 0, miss = 0;
    for (size_t i = 0; i < n * 3; ++i) {
        size_t v = tris[i] > nv ? nv : tris[i];
        if (t - stamp[v] >= (int64_t)cache) { ++miss; stamp[v] = t; ++t; }
    }
    free(stamp);
    return (double)miss / (double)n;
}

static int cmp_u64(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static uint64_t key_of(const uint16_t *t) { return (uint64_t)t[0] | (uint64_t)t[1] << 16 | (uint64_t)t[2] << 32; }

static int same_triangles(const uint16_t *a, const uint16_t *b, size_t n) {
    uint64_t *ka = malloc(2 * n * sizeof *ka);
    if (!ka) return 0;
    uint64_t *kb = ka + n;
    for (size_t i = 0; i < n; ++i) { ka[i] = key_of(a + 3 * i); kb[i] = key_of(b + 3 * i); }
    qsort(ka, n, sizeof *ka, cmp_u64);
    qsort(kb, n, sizeof *kb, cmp_u64);
    const int same = memcmp(ka, kb, n * sizeof *ka) == 0;
    free(ka);
    return same;
}

int skyrim_meshopt_reorder(uint16_t *tris, size_t n, size_t nv) {
    if (!tris) return -1;
    if (n == 0) return 0;
    if (n > 65535 || nv == 0 || nv > 65536) return -1;
    const size_t m = n * 3;
    for (size_t i = 0; i < m; ++i)
        if (tris[i] >= nv) return -1;
    make_tables();

    uint32_t *start = calloc(nv + 1, sizeof *start);
    uint32_t *list = malloc(m * sizeof *list);
    int32_t *active = calloc(nv, sizeof *active);
    int32_t *cpos = malloc(nv * sizeof *cpos);
    float *vs = malloc(nv * sizeof *vs);
    float *ts = malloc(n * sizeof *ts);
    uint8_t *done = calloc(n, 1);
    uint16_t *out = malloc(m * sizeof *out);
    uint32_t *fill = calloc(nv, sizeof *fill);
    int rc = -1;
    if (!start || !list || !active || !cpos || !vs || !ts || !done || !out || !fill) goto finish;

    for (size_t i = 0; i < m; ++i) ++start[tris[i] + 1];
    for (size_t v = 0; v < nv; ++v) start[v + 1] += start[v];
    for (size_t t = 0; t < n; ++t)
        for (int k = 0; k < 3; ++k) {
            const uint16_t v = tris[3 * t + k];
            list[start[v] + fill[v]++] = (uint32_t)t;
        }
    for (size_t v = 0; v < nv; ++v) {
        active[v] = (int32_t)fill[v];
        cpos[v] = -1;
        vs[v] = vertex_score(-1, active[v]);
    }
    int best = -1;
    float best_score = -1e30f;
    for (size_t t = 0; t < n; ++t) {
        ts[t] = vs[tris[3 * t]] + vs[tris[3 * t + 1]] + vs[tris[3 * t + 2]];
        if (ts[t] > best_score) { best_score = ts[t]; best = (int)t; }
    }

    int32_t cache[CACHE + 3];
    int cache_n = 0;
    size_t out_n = 0;
    while (out_n < n) {
        if (best < 0 || done[best]) {
            best_score = -1e30f;
            best = -1;
            for (size_t t = 0; t < n; ++t)
                if (!done[t] && ts[t] > best_score) { best_score = ts[t]; best = (int)t; }
            if (best < 0) goto finish;                    /* cannot happen: out_n < n */
        }
        const size_t t = (size_t)best;
        done[t] = 1;
        memcpy(out + 3 * out_n, tris + 3 * t, 3 * sizeof *out);
        ++out_n;
        for (int k = 0; k < 3; ++k) {
            const uint16_t v = tris[3 * t + k];
            uint32_t *l = list + start[v];
            for (int32_t j = 0; j < active[v]; ++j)
                if (l[j] == t) { l[j] = l[active[v] - 1]; l[active[v] - 1] = (uint32_t)t; break; }
            --active[v];
        }
        int32_t fresh[CACHE + 3];
        int fresh_n = 0;
        for (int k = 0; k < 3; ++k) {
            const int32_t v = tris[3 * t + k];
            int seen = 0;
            for (int j = 0; j < fresh_n; ++j) if (fresh[j] == v) seen = 1;
            if (!seen) fresh[fresh_n++] = v;
        }
        for (int j = 0; j < cache_n; ++j) {
            int seen = 0;
            for (int q = 0; q < fresh_n; ++q) if (fresh[q] == cache[j]) { seen = 1; break; }
            if (!seen) fresh[fresh_n++] = cache[j];
        }
        for (int j = 0; j < cache_n; ++j) cpos[cache[j]] = -1;
        for (int j = 0; j < fresh_n; ++j) cpos[fresh[j]] = j < CACHE ? j : -1;
        best = -1;
        best_score = -1e30f;
        for (int j = 0; j < fresh_n; ++j) {
            const int32_t v = fresh[j];
            vs[v] = vertex_score(cpos[v], active[v]);
            const uint32_t *l = list + start[v];
            for (int32_t q = 0; q < active[v]; ++q) {
                const uint32_t u = l[q];
                ts[u] = vs[tris[3 * u]] + vs[tris[3 * u + 1]] + vs[tris[3 * u + 2]];
                if (ts[u] > best_score) { best_score = ts[u]; best = (int)u; }
            }
        }
        cache_n = fresh_n < CACHE ? fresh_n : CACHE;
        memcpy(cache, fresh, (size_t)cache_n * sizeof *cache);
    }
    if (!same_triangles(tris, out, n)) { rc = -2; goto finish; }
    memcpy(tris, out, m * sizeof *tris);
    rc = 0;
finish:
    free(start); free(list); free(active); free(cpos); free(vs); free(ts); free(done); free(out); free(fill);
    return rc;
}

/* ---- NIF reading ---------------------------------------------------------------------------- */

typedef struct { const uint8_t *b; size_t o, n; int bad; } Rd;

static uint32_t u32(Rd *r) {
    if (r->o + 4 > r->n) { r->bad = 1; return 0; }
    const uint8_t *p = r->b + r->o;
    r->o += 4;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int32_t i32(Rd *r) { return (int32_t)u32(r); }
static uint32_t u16(Rd *r) {
    if (r->o + 2 > r->n) { r->bad = 1; return 0; }
    const uint8_t *p = r->b + r->o;
    r->o += 2;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}
static uint32_t u8(Rd *r) {
    if (r->o + 1 > r->n) { r->bad = 1; return 0; }
    return r->b[r->o++];
}
static void skip(Rd *r, size_t k) {
    if (k > r->n - r->o) { r->bad = 1; r->o = r->n; return; }
    r->o += k;
}

typedef struct { size_t off, size; uint16_t type; } Block;
typedef struct {
    const uint8_t *b;
    size_t nblocks;
    Block *blocks;
    const char **names;       /* block type names (not NUL-terminated) */
    size_t *name_len;
    size_t ntypes;
} Nif;

static int is_type(const Nif *h, long block, const char *name) {
    if (block < 0 || (size_t)block >= h->nblocks) return 0;
    const uint16_t t = h->blocks[block].type;
    return strlen(name) == h->name_len[t] && memcmp(h->names[t], name, h->name_len[t]) == 0;
}

static void nif_free(Nif *h) { free(h->blocks); free(h->names); free(h->name_len); }

static int nif_header(const uint8_t *b, size_t size, Nif *h) {
    memset(h, 0, sizeof *h);
    h->b = b;
    size_t nl = 0;
    while (nl < 128 && nl < size && b[nl] != '\n') ++nl;
    if (nl >= 128 || nl >= size || nl < 20 || memcmp(b, "Gamebryo File Format", 20)) return -1;
    Rd r = {b, nl + 1, size, 0};
    if (u32(&r) != 0x14020007u) return -1;
    if (u8(&r) != 1) return -1;                              /* little endian */
    const uint32_t user = u32(&r);
    const uint32_t nblocks = u32(&r);
    const uint32_t bs = u32(&r);
    if (r.bad || user != 12 || bs != 83 || nblocks == 0 || nblocks > 100000) return -1;
    for (int k = 0; k < 3; ++k) { const uint32_t len = u8(&r); skip(&r, len); }
    const uint32_t ntypes = u16(&r);
    if (r.bad || ntypes == 0 || ntypes > 4096) return -1;
    h->names = calloc(ntypes, sizeof *h->names);
    h->name_len = calloc(ntypes, sizeof *h->name_len);
    h->blocks = calloc(nblocks, sizeof *h->blocks);
    if (!h->names || !h->name_len || !h->blocks) { nif_free(h); return -1; }
    h->ntypes = ntypes;
    for (uint32_t i = 0; i < ntypes; ++i) {
        const uint32_t len = u32(&r);
        if (r.bad || len > 256 || len > r.n - r.o) { nif_free(h); return -1; }
        h->names[i] = (const char *)b + r.o;
        h->name_len[i] = len;
        skip(&r, len);
    }
    for (uint32_t i = 0; i < nblocks; ++i) {
        const uint32_t t = u16(&r) & 0x7FFF;
        if (t >= ntypes) r.bad = 1;
        h->blocks[i].type = (uint16_t)t;
    }
    for (uint32_t i = 0; i < nblocks; ++i) h->blocks[i].size = u32(&r);
    const uint32_t nstrings = u32(&r);
    u32(&r);
    if (nstrings > 1000000) r.bad = 1;
    for (uint32_t i = 0; !r.bad && i < nstrings; ++i) { const uint32_t len = u32(&r); skip(&r, len); }
    const uint32_t ngroups = u32(&r);
    if (ngroups > 1000000) r.bad = 1;
    skip(&r, (size_t)ngroups * 4);
    if (r.bad) { nif_free(h); return -1; }
    size_t o = r.o;
    for (uint32_t i = 0; i < nblocks; ++i) {
        h->blocks[i].off = o;
        if (h->blocks[i].size > size - o) { nif_free(h); return -1; }
        o += h->blocks[i].size;
    }
    h->nblocks = nblocks;
    return 0;
}

/* ---- applying the reordering to one array of triangles ----------------------------------------- */

static void stats_add(SkyrimMeshoptStats *s, size_t n, double before, double after, int changed) {
    s->triangles += (double)n;
    s->acmr_before += before * (double)n;
    s->acmr_after += after * (double)n;
    if (changed) ++s->reordered; else ++s->kept_worse;
}

/* p points at n little-endian index triples. */
static void reorder_array(uint8_t *p, size_t n, size_t nv, SkyrimMeshoptStats *s) {
    if (n < 2) return;
    if (n > 65535 || nv == 0 || nv > 65536) { ++s->unreadable; return; }
    uint16_t *a = malloc(2 * n * 3 * sizeof *a);
    if (!a) { ++s->unreadable; return; }
    uint16_t *b = a + n * 3;
    for (size_t i = 0; i < n * 3; ++i) a[i] = (uint16_t)(p[2 * i] | p[2 * i + 1] << 8);
    memcpy(b, a, n * 3 * sizeof *a);
    if (skyrim_meshopt_reorder(b, n, nv) != 0) { ++s->unreadable; free(a); return; }
    const double before = skyrim_meshopt_acmr(a, n, nv, 16), after = skyrim_meshopt_acmr(b, n, nv, 16);
    if (after < before - 1e-9) {
        for (size_t i = 0; i < n * 3; ++i) { p[2 * i] = (uint8_t)b[i]; p[2 * i + 1] = (uint8_t)(b[i] >> 8); }
        stats_add(s, n, before, after, 1);
    } else {
        stats_add(s, n, before, before, 0);
    }
    free(a);
}

/* ---- NiTriShape / BSSegmentedTriShape / NiTriShapeData ------------------------------------------ */

typedef struct {
    int ok, segmented;
    int32_t data, skin, shader, alpha;
    size_t seg_off;
    uint32_t nseg;
} Shape;

static void parse_shape(const Nif *h, size_t bi, Shape *s) {
    memset(s, 0, sizeof *s);
    const Block *bl = &h->blocks[bi];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    s->segmented = is_type(h, (long)bi, "BSSegmentedTriShape");
    i32(&r);
    const uint32_t ne = u32(&r);
    if (ne > 4096) return;
    skip(&r, (size_t)ne * 4);
    i32(&r);
    u32(&r);
    skip(&r, 52);
    i32(&r);
    s->data = i32(&r);
    s->skin = i32(&r);
    const uint32_t nm = u32(&r);
    if (nm > 4096) return;
    skip(&r, (size_t)nm * 8);
    i32(&r);
    u8(&r);
    s->shader = i32(&r);
    s->alpha = i32(&r);
    if (s->segmented) {
        s->nseg = u32(&r);
        if (s->nseg > 4096) return;
        s->seg_off = r.o;
        skip(&r, (size_t)s->nseg * 9);
    }
    s->ok = !r.bad && r.o == r.n;
}

/* Finds the triangle array of a NiTriShapeData that parses to exactly its recorded size. */
static int locate_triangles(const Nif *h, long block, size_t *tri_off, uint32_t *ntri, uint32_t *nv) {
    if (!is_type(h, block, "NiTriShapeData")) return -1;
    const Block *bl = &h->blocks[block];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    i32(&r);
    const uint32_t verts = u16(&r);
    u8(&r);
    u8(&r);
    if (u8(&r)) skip(&r, (size_t)verts * 12);
    const uint32_t flags = u16(&r);
    u32(&r);
    if (u8(&r)) {
        skip(&r, (size_t)verts * 12);
        if (flags & 4096) skip(&r, (size_t)verts * 24);
    }
    skip(&r, 16);
    if (u8(&r)) skip(&r, (size_t)verts * 16);
    if (flags & 1) skip(&r, (size_t)verts * 8);
    u16(&r);
    i32(&r);
    const uint32_t tris = u16(&r);
    const uint32_t points = u32(&r);
    if (r.bad || points != tris * 3) return -1;
    if (u8(&r)) { *tri_off = r.o; skip(&r, (size_t)tris * 6); } else { *tri_off = 0; }
    const uint32_t groups = u16(&r);
    for (uint32_t i = 0; !r.bad && i < groups; ++i) { const uint32_t c = u16(&r); skip(&r, (size_t)c * 2); }
    if (r.bad || r.o != r.n || *tri_off == 0) return -1;
    *ntri = tris;
    *nv = verts;
    return 0;
}

typedef struct { uint32_t start, count; } Range;
static int cmp_range(const void *a, const void *b) {
    const Range *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start;
}

static void reorder_shape_data(uint8_t *nif, const Nif *h, const Shape *s, SkyrimMeshoptStats *st) {
    size_t tri_off;
    uint32_t ntri, nv;
    if (locate_triangles(h, s->data, &tri_off, &ntri, &nv) != 0) { ++st->unreadable; return; }
    if (!s->segmented) { reorder_array(nif + tri_off, ntri, nv, st); return; }
    /* A segment is (flags, first index, triangle count). Reorder inside each one only. */
    Range *r = malloc((s->nseg ? s->nseg : 1) * sizeof *r);
    if (!r) { ++st->unreadable; return; }
    uint32_t k = 0;
    for (uint32_t i = 0; i < s->nseg; ++i) {
        const uint8_t *p = h->b + s->seg_off + 9 * (size_t)i;
        const uint32_t first = (uint32_t)p[1] | (uint32_t)p[2] << 8 | (uint32_t)p[3] << 16 | (uint32_t)p[4] << 24;
        const uint32_t count = (uint32_t)p[5] | (uint32_t)p[6] << 8 | (uint32_t)p[7] << 16 | (uint32_t)p[8] << 24;
        if (!count) continue;
        if (first % 3 || first / 3 > ntri || count > ntri - first / 3) { ++st->unreadable; free(r); return; }
        r[k].start = first / 3;
        r[k].count = count;
        ++k;
    }
    qsort(r, k, sizeof *r, cmp_range);
    for (uint32_t i = 1; i < k; ++i)
        if (r[i].start < r[i - 1].start + r[i - 1].count) { ++st->unreadable; free(r); return; }
    for (uint32_t i = 0; i < k; ++i) reorder_array(nif + tri_off + 6 * (size_t)r[i].start, r[i].count, nv, st);
    free(r);
}

/* ---- NiSkinPartition ------------------------------------------------------------------------------ */

/* Walks one NiSkinPartition block; with `apply` the triangle lists are reordered. Returns 0 when the
 * block parses to exactly its recorded size. */
static int walk_partitions(uint8_t *nif, const Nif *h, long block, int apply, SkyrimMeshoptStats *st) {
    const Block *bl = &h->blocks[block];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    const uint32_t count = u32(&r);
    if (count > 4096) return -1;
    for (uint32_t i = 0; i < count && !r.bad; ++i) {
        const uint32_t nv = u16(&r), nt = u16(&r), nb = u16(&r), ns = u16(&r), nw = u16(&r);
        skip(&r, (size_t)nb * 2);
        if (u8(&r)) skip(&r, (size_t)nv * 2);
        if (u8(&r)) skip(&r, (size_t)nv * nw * 4);
        size_t strip_total = 0;
        for (uint32_t j = 0; j < ns && !r.bad; ++j) strip_total += u16(&r);
        size_t faces = 0;
        if (u8(&r)) {
            if (ns == 0) { faces = r.o; skip(&r, (size_t)nt * 6); } else skip(&r, strip_total * 2);
        }
        if (u8(&r)) skip(&r, (size_t)nv * nw);
        u16(&r);
        if (r.bad) break;
        if (apply) {
            ++st->partitions;
            if (ns) ++st->skipped_other;
            else if (faces) reorder_array(nif + faces, nt, nv, st);
        }
    }
    return r.bad || r.o != r.n ? -1 : 0;
}

/* ---- one NIF --------------------------------------------------------------------------------------- */

int skyrim_meshopt_nif(uint8_t *nif, size_t size, unsigned targets, SkyrimMeshoptStats *stats) {
    SkyrimMeshoptStats scratch;
    if (!stats) stats = &scratch;
    memset(stats, 0, sizeof *stats);
    if (!nif || size < 64) return -1;
    Nif h;
    if (nif_header(nif, size, &h) != 0) return -1;
    int rc = 0;
    Shape *shapes = calloc(h.nblocks, sizeof *shapes);
    uint8_t *data_refs = calloc(h.nblocks, 1);
    uint8_t *partition_done = calloc(h.nblocks, 1);
    if (!shapes || !data_refs || !partition_done) { rc = -1; goto finish; }
    for (size_t i = 0; i < h.nblocks; ++i) {
        if (!is_type(&h, (long)i, "NiTriShape") && !is_type(&h, (long)i, "BSSegmentedTriShape")) continue;
        parse_shape(&h, i, &shapes[i]);
        shapes[i].segmented = shapes[i].segmented ? 1 : 0;
        if (shapes[i].ok && shapes[i].data >= 0 && (size_t)shapes[i].data < h.nblocks && data_refs[shapes[i].data] < 255)
            ++data_refs[shapes[i].data];
    }
    for (size_t i = 0; i < h.nblocks; ++i) {
        if (!is_type(&h, (long)i, "NiTriShape") && !is_type(&h, (long)i, "BSSegmentedTriShape")) continue;
        const Shape *s = &shapes[i];
        ++stats->shapes;
        if (!s->ok) { ++stats->unreadable; continue; }
        const int skinned = s->skin >= 0;
        const int want_partitions = skinned && (targets & SKYRIM_MESHOPT_PARTITIONS);
        const int want_data = (skinned ? targets & SKYRIM_MESHOPT_SKINNED_SHAPES : targets & SKYRIM_MESHOPT_SHAPES) != 0;
        if (!want_partitions && !want_data) continue;
        /* Only lit, opaque (or alpha-tested) shapes: the order of blended triangles is visible. */
        if (!is_type(&h, s->shader, "BSLightingShaderProperty")) { ++stats->skipped_other; continue; }
        if (s->alpha >= 0) {
            if (!is_type(&h, s->alpha, "NiAlphaProperty")) { ++stats->skipped_other; continue; }
            const Block *ab = &h.blocks[s->alpha];
            Rd r = {h.b, ab->off, ab->off + ab->size, 0};
            i32(&r);
            const uint32_t ne = u32(&r);
            if (ne > 4096) { ++stats->unreadable; continue; }
            skip(&r, (size_t)ne * 4);
            i32(&r);
            const uint32_t flags = u16(&r);
            if (r.bad) { ++stats->unreadable; continue; }
            if (flags & 1) { ++stats->skipped_blend; continue; }
        }
        if (s->data < 0 || (size_t)s->data >= h.nblocks || data_refs[s->data] != 1) { ++stats->skipped_other; continue; }
        if (want_data) reorder_shape_data(nif, &h, s, stats);
        if (want_partitions) {
            if (!is_type(&h, s->skin, "BSDismemberSkinInstance") && !is_type(&h, s->skin, "NiSkinInstance")) { ++stats->skipped_other; continue; }
            const Block *kb = &h.blocks[s->skin];
            Rd r = {h.b, kb->off, kb->off + kb->size, 0};
            i32(&r);
            const int32_t part = i32(&r);
            if (r.bad || !is_type(&h, part, "NiSkinPartition")) { ++stats->skipped_other; continue; }
            if (partition_done[part]) continue;
            partition_done[part] = 1;
            if (walk_partitions(nif, &h, part, 0, stats) != 0) { ++stats->unreadable; continue; }
            walk_partitions(nif, &h, part, 1, stats);
        }
    }
finish:
    free(shapes);
    free(data_refs);
    free(partition_done);
    nif_free(&h);
    return rc;
}
