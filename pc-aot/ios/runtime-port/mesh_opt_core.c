/* SPDX-License-Identifier: GPL-3.0-only */
#include "mesh_opt_core.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define CACHE 32            /* modelled cache size of the ordering heuristic (Forsyth) */
#define MAX_VALENCE_TABLE 64

/* ---- triangle order ---------------------------------------------------------------------- */

static float cache_score_table[CACHE];
static float valence_score_table[MAX_VALENCE_TABLE];
static pthread_once_t score_tables_once = PTHREAD_ONCE_INIT;

static void make_tables(void) {
    for (int i = 0; i < CACHE; ++i) {
        if (i < 3) cache_score_table[i] = 0.75f;
        else cache_score_table[i] = (float)pow(1.0 - (double)(i - 3) / (double)(CACHE - 3), 1.5);
    }
    for (int i = 0; i < MAX_VALENCE_TABLE; ++i)
        valence_score_table[i] = i ? (float)(2.0 * pow((double)i, -0.5)) : 0.0f;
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
    if (pthread_once(&score_tables_once, make_tables) != 0) return -1;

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
    size_t out_n = 0, first_remaining = 0;
    while (out_n < n) {
        if (best < 0 || done[best]) {
            const int no_local_candidate = best < 0;
            best_score = -1e30f;
            best = -1;
            while (first_remaining < n && done[first_remaining]) ++first_remaining;
            /* Without a local candidate, none of the remaining triangles has a
             * cached vertex. Three vertices of valence one give the maximum
             * possible score. The first match also wins the original tie. */
            const float disconnected_max = 3.0f * valence_score_table[1];
            for (size_t u = first_remaining; u < n; ++u) {
                if (done[u] || ts[u] <= best_score) continue;
                best_score = ts[u];
                best = (int)u;
                if (no_local_candidate && best_score == disconnected_max) break;
            }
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
        /* The old cache already contains unique vertices. Only the three
         * corners we just moved to its front can duplicate an old entry. */
        const uint16_t *corners = tris + 3 * t;
        for (int j = 0; j < cache_n; ++j) {
            const int32_t v = cache[j];
            if (v != corners[0] && v != corners[1] && v != corners[2]) fresh[fresh_n++] = v;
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

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

typedef struct { size_t off, size; uint16_t type; } Block;
typedef struct {
    const uint8_t *b;
    size_t size;
    size_t nblocks;
    Block *blocks;
    const char **names;       /* block type names (not NUL-terminated) */
    size_t *name_len;
    size_t ntypes;
    size_t sizes_off;         /* where the block size table starts in the header */
    size_t first_block, end_blocks, strings_off;
    uint32_t strings_count;
} Nif;

static int is_type(const Nif *h, long block, const char *name) {
    if (block < 0 || (size_t)block >= h->nblocks) return 0;
    const uint16_t t = h->blocks[block].type;
    return strlen(name) == h->name_len[t] && memcmp(h->names[t], name, h->name_len[t]) == 0;
}

static void nif_free(Nif *h) { free(h->blocks); free(h->names); free(h->name_len); memset(h, 0, sizeof *h); }

static int nif_header(const uint8_t *b, size_t size, Nif *h) {
    memset(h, 0, sizeof *h);
    h->b = b;
    h->size = size;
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
    h->sizes_off = r.o;
    for (uint32_t i = 0; i < nblocks; ++i) h->blocks[i].size = u32(&r);
    const uint32_t nstrings = u32(&r);
    u32(&r);
    h->strings_off = r.o;
    h->strings_count = nstrings;
    if (nstrings > 1000000) r.bad = 1;
    for (uint32_t i = 0; !r.bad && i < nstrings; ++i) { const uint32_t len = u32(&r); skip(&r, len); }
    const uint32_t ngroups = u32(&r);
    if (ngroups > 1000000) r.bad = 1;
    skip(&r, (size_t)ngroups * 4);
    if (r.bad) { nif_free(h); return -1; }
    size_t o = r.o;
    h->first_block = o;
    for (uint32_t i = 0; i < nblocks; ++i) {
        h->blocks[i].off = o;
        if (h->blocks[i].size > size - o) { nif_free(h); return -1; }
        o += h->blocks[i].size;
    }
    h->end_blocks = o;
    h->nblocks = nblocks;
    return 0;
}

/* Import writers need the same bounded classic block-table validation. */
int skyrim_classic_nif_layout(const uint8_t *bytes,size_t size,size_t max_blocks) {
    Nif n={0};
    if (!bytes || nif_header(bytes,size,&n)) return 0;
    int ok=n.nblocks<=max_blocks && n.end_blocks<=size && size-n.end_blocks==8 &&
        bytes[n.end_blocks]==1 && !bytes[n.end_blocks+1] && !bytes[n.end_blocks+2] && !bytes[n.end_blocks+3];
    if(ok) {
        Rd footer={bytes,n.end_blocks+4,size,0};
        ok=u32(&footer)<n.nblocks;
    }
    nif_free(&n);
    return ok;
}

/* ---- statistics and in-place helpers --------------------------------------------------------- */

static void stats_add(SkyrimMeshoptStats *s, size_t n, double before, double after, int changed) {
    s->triangles += (double)n;
    s->acmr_before += before * (double)n;
    s->acmr_after += after * (double)n;
    if (changed) ++s->reordered; else ++s->kept_worse;
}

/* Reorders n triangles of a uint16 array when the result is better (ACMR, 16-entry cache). Returns 1 when
 * the array changed. */
static int improve_order(uint16_t *t, size_t n, size_t nv, SkyrimMeshoptStats *s) {
    if (n < 2) return 0;
    if (n > 65535 || nv == 0 || nv > 65536) { ++s->unreadable; return 0; }
    uint16_t *b = malloc(n * 3 * sizeof *b);
    if (!b) { ++s->unreadable; return 0; }
    memcpy(b, t, n * 3 * sizeof *b);
    if (skyrim_meshopt_reorder(b, n, nv) != 0) { ++s->unreadable; free(b); return 0; }
    const double before = skyrim_meshopt_acmr(t, n, nv, 16), after = skyrim_meshopt_acmr(b, n, nv, 16);
    int changed = 0;
    if (after < before - 1e-9) { memcpy(t, b, n * 3 * sizeof *b); changed = 1; stats_add(s, n, before, after, 1); }
    else stats_add(s, n, before, before, 0);
    free(b);
    return changed;
}

static void read_tris(const uint8_t *p, size_t n, uint16_t *out) { for (size_t i = 0; i < n * 3; ++i) out[i] = (uint16_t)get16(p + 2 * i); }
static void write_tris(uint8_t *p, size_t n, const uint16_t *t) { for (size_t i = 0; i < n * 3; ++i) put16(p + 2 * i, t[i]); }

/* New vertex numbers by first use in the triangle list; vertices never used keep their relative order at the end. */
static int first_use_order(const uint16_t *tris, size_t n, size_t nv, uint32_t *newidx) {
    for (size_t v = 0; v < nv; ++v) newidx[v] = 0xFFFFFFFFu;
    uint32_t next = 0;
    for (size_t i = 0; i < n * 3; ++i) {
        if (tris[i] >= nv) return -1;
        if (newidx[tris[i]] == 0xFFFFFFFFu) newidx[tris[i]] = next++;
    }
    for (size_t v = 0; v < nv; ++v)
        if (newidx[v] == 0xFFFFFFFFu) newidx[v] = next++;
    return 0;
}

/* ---- NiTriShape / BSSegmentedTriShape --------------------------------------------------------- */

typedef struct {
    int ok, segmented;
    int32_t name, ctrl, coll, data, skin, shader, alpha;
    uint32_t extra;
    size_t seg_off, xform_off;  /* xform_off: the flags word followed by the 52-byte transform */
    uint32_t nseg;
} Shape;

static void parse_shape(const Nif *h, size_t bi, Shape *s) {
    memset(s, 0, sizeof *s);
    const Block *bl = &h->blocks[bi];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    s->segmented = is_type(h, (long)bi, "BSSegmentedTriShape");
    s->name = i32(&r);
    s->extra = u32(&r);
    if (s->extra > 4096) return;
    skip(&r, (size_t)s->extra * 4);
    s->ctrl = i32(&r);
    s->xform_off = r.o;
    u32(&r);
    skip(&r, 52);
    s->coll = i32(&r);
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

/* ---- NiTriShapeData as arrays ------------------------------------------------------------------ */

typedef struct {
    uint32_t nv, ntri;
    int32_t group, addl;
    uint8_t keep, compress, has_verts, has_normals, has_colors, has_tris;
    uint16_t flags, consistency;
    uint32_t crc;
    uint8_t bound[16];
    int tang, uv;
    uint8_t *verts, *normals, *tan, *bitan, *colors, *uvs;
    uint16_t *tris;
    uint32_t ngroups;
    uint32_t *gcount;
    uint16_t **gidx;
    uint8_t *blob;
} Geom;

static void geom_free(Geom *g) {
    if (g->gidx) for (uint32_t i = 0; i < g->ngroups; ++i) free(g->gidx[i]);
    free(g->gidx); free(g->gcount); free(g->tris); free(g->blob);
    free(g->verts); free(g->normals); free(g->tan); free(g->bitan); free(g->colors); free(g->uvs);
    memset(g, 0, sizeof *g);
}

static uint8_t *dup_bytes(const uint8_t *p, size_t n) { uint8_t *d = malloc(n ? n : 1); if (d && n) memcpy(d, p, n); return d; }

static int geom_parse(const uint8_t *b, size_t size, Geom *g) {
    memset(g, 0, sizeof *g);
    Rd r = {b, 0, size, 0};
    g->group = i32(&r);
    g->nv = u16(&r);
    g->keep = (uint8_t)u8(&r);
    g->compress = (uint8_t)u8(&r);
    const size_t nv = g->nv;
    g->has_verts = (uint8_t)u8(&r);
    size_t at = r.o;
    if (g->has_verts) { skip(&r, nv * 12); g->verts = dup_bytes(b + at, nv * 12); }
    g->flags = (uint16_t)u16(&r);
    g->crc = u32(&r);
    g->has_normals = (uint8_t)u8(&r);
    if (g->has_normals) {
        at = r.o; skip(&r, nv * 12); g->normals = dup_bytes(b + at, nv * 12);
        if (g->flags & 4096) {
            g->tang = 1;
            at = r.o; skip(&r, nv * 12); g->tan = dup_bytes(b + at, nv * 12);
            at = r.o; skip(&r, nv * 12); g->bitan = dup_bytes(b + at, nv * 12);
        }
    }
    at = r.o; skip(&r, 16);
    if (!r.bad) memcpy(g->bound, b + at, 16);
    g->has_colors = (uint8_t)u8(&r);
    if (g->has_colors) { at = r.o; skip(&r, nv * 16); g->colors = dup_bytes(b + at, nv * 16); }
    if (g->flags & 1) { g->uv = 1; at = r.o; skip(&r, nv * 8); g->uvs = dup_bytes(b + at, nv * 8); }
    g->consistency = (uint16_t)u16(&r);
    g->addl = i32(&r);
    g->ntri = u16(&r);
    const uint32_t points = u32(&r);
    if (r.bad || points != g->ntri * 3) goto fail;
    g->has_tris = (uint8_t)u8(&r);
    if (g->has_tris) {
        g->tris = malloc((size_t)g->ntri * 3 * sizeof *g->tris + 2);
        if (!g->tris) goto fail;
        at = r.o; skip(&r, (size_t)g->ntri * 6);
        if (r.bad) goto fail;
        read_tris(b + at, g->ntri, g->tris);
    }
    g->ngroups = u16(&r);
    if (g->ngroups) {
        g->gcount = calloc(g->ngroups, sizeof *g->gcount);
        g->gidx = calloc(g->ngroups, sizeof *g->gidx);
        if (!g->gcount || !g->gidx) goto fail;
        for (uint32_t i = 0; i < g->ngroups && !r.bad; ++i) {
            g->gcount[i] = u16(&r);
            at = r.o; skip(&r, (size_t)g->gcount[i] * 2);
            if (r.bad) break;
            g->gidx[i] = malloc((size_t)g->gcount[i] * 2 + 2);
            if (!g->gidx[i]) goto fail;
            for (uint32_t k = 0; k < g->gcount[i]; ++k) g->gidx[i][k] = (uint16_t)get16(b + at + 2 * k);
        }
    }
    if (r.bad || r.o != size || !g->has_tris) goto fail;
    return 0;
fail:
    geom_free(g);
    return -1;
}

static size_t geom_size(const Geom *g) {
    const size_t nv = g->nv;
    size_t n = 4 + 2 + 2 + 1 + (g->has_verts ? nv * 12 : 0) + 2 + 4 + 1;
    if (g->has_normals) n += nv * 12 + (g->tang ? nv * 24 : 0);
    n += 16 + 1 + (g->has_colors ? nv * 16 : 0) + (g->uv ? nv * 8 : 0) + 2 + 4 + 2 + 4 + 1 + (size_t)g->ntri * 6 + 2;
    for (uint32_t i = 0; i < g->ngroups; ++i) n += 2 + (size_t)g->gcount[i] * 2;
    return n;
}

static uint8_t *geom_write(const Geom *g, size_t *out_size) {
    const size_t total = geom_size(g), nv = g->nv;
    uint8_t *o = malloc(total), *p = o;
    if (!o) return NULL;
    put32(p, (uint32_t)g->group); p += 4;
    put16(p, g->nv); p += 2;
    *p++ = g->keep; *p++ = g->compress; *p++ = g->has_verts;
    if (g->has_verts) { memcpy(p, g->verts, nv * 12); p += nv * 12; }
    put16(p, g->flags); p += 2;
    put32(p, g->crc); p += 4;
    *p++ = g->has_normals;
    if (g->has_normals) {
        memcpy(p, g->normals, nv * 12); p += nv * 12;
        if (g->tang) { memcpy(p, g->tan, nv * 12); p += nv * 12; memcpy(p, g->bitan, nv * 12); p += nv * 12; }
    }
    memcpy(p, g->bound, 16); p += 16;
    *p++ = g->has_colors;
    if (g->has_colors) { memcpy(p, g->colors, nv * 16); p += nv * 16; }
    if (g->uv) { memcpy(p, g->uvs, nv * 8); p += nv * 8; }
    put16(p, g->consistency); p += 2;
    put32(p, (uint32_t)g->addl); p += 4;
    put16(p, g->ntri); p += 2;
    put32(p, g->ntri * 3); p += 4;
    *p++ = 1;
    write_tris(p, g->ntri, g->tris); p += (size_t)g->ntri * 6;
    put16(p, g->ngroups); p += 2;
    for (uint32_t i = 0; i < g->ngroups; ++i) {
        put16(p, g->gcount[i]); p += 2;
        for (uint32_t k = 0; k < g->gcount[i]; ++k) { put16(p, g->gidx[i][k]); p += 2; }
    }
    if ((size_t)(p - o) != total) { free(o); return NULL; }
    *out_size = total;
    return o;
}

/* Rebuilds every per-vertex array from `src_of_new` (new index -> old index) and renumbers triangles and
 * match groups with `newidx` (old -> new, 0xFFFFFFFF = dropped). */
static int geom_gather(Geom *g, size_t new_nv, const uint32_t *src_of_new, const uint32_t *newidx) {
    uint8_t **arrays[6] = {&g->verts, &g->normals, &g->tan, &g->bitan, &g->colors, &g->uvs};
    const size_t rows[6] = {12, 12, 12, 12, 16, 8};
    for (int a = 0; a < 6; ++a) {
        if (!*arrays[a]) continue;
        uint8_t *n = malloc(new_nv * rows[a] + 1);
        if (!n) return -1;
        for (size_t i = 0; i < new_nv; ++i) memcpy(n + i * rows[a], *arrays[a] + (size_t)src_of_new[i] * rows[a], rows[a]);
        free(*arrays[a]);
        *arrays[a] = n;
    }
    for (size_t i = 0; i < (size_t)g->ntri * 3; ++i) g->tris[i] = (uint16_t)newidx[g->tris[i]];
    for (uint32_t gi = 0; gi < g->ngroups; ++gi) {
        uint32_t keep = 0;
        for (uint32_t k = 0; k < g->gcount[gi]; ++k) {
            const uint32_t v = newidx[g->gidx[gi][k]];
            if (v == 0xFFFFFFFFu) continue;
            int seen = 0;
            for (uint32_t q = 0; q < keep; ++q) if (g->gidx[gi][q] == v) { seen = 1; break; }
            if (!seen) g->gidx[gi][keep++] = (uint16_t)v;
        }
        g->gcount[gi] = keep;
    }
    g->nv = (uint32_t)new_nv;
    return 0;
}

static int geom_renumber_by_use(Geom *g) {
    const size_t nv = g->nv;
    if (nv < 2) return 0;
    uint32_t *newidx = malloc(nv * sizeof *newidx), *src = malloc(nv * sizeof *src);
    if (!newidx || !src) { free(newidx); free(src); return -1; }
    if (first_use_order(g->tris, g->ntri, nv, newidx) != 0) { free(newidx); free(src); return -1; }
    int identity = 1;
    for (size_t v = 0; v < nv; ++v) { src[newidx[v]] = (uint32_t)v; if (newidx[v] != v) identity = 0; }
    int rc = identity ? 0 : geom_gather(g, nv, src, newidx);
    free(newidx); free(src);
    return rc ? -1 : (identity ? 0 : 1);
}

/* Merges identical vertices; drops vertices nothing uses and triangles that became zero-area. */
static int geom_weld(Geom *g, SkyrimMeshoptStats *st) {
    const size_t nv = g->nv;
    if (nv < 2) return 0;
    const size_t row = (g->has_verts ? 12 : 0) + (g->normals ? 12 : 0) + (g->tan ? 24 : 0) + (g->colors ? 16 : 0) + (g->uvs ? 8 : 0);
    if (!row) return 0;
    uint8_t *rows = malloc(nv * row);
    uint32_t *map = malloc(nv * sizeof *map), *table = NULL, *src = NULL, *newidx = NULL;
    uint8_t *used = NULL;
    size_t cap = 1;
    int rc = -1;
    if (!rows || !map) goto done;
    for (size_t v = 0; v < nv; ++v) {
        uint8_t *p = rows + v * row;
        if (g->verts) { memcpy(p, g->verts + v * 12, 12); p += 12; }
        if (g->normals) { memcpy(p, g->normals + v * 12, 12); p += 12; }
        if (g->tan) { memcpy(p, g->tan + v * 12, 12); p += 12; memcpy(p, g->bitan + v * 12, 12); p += 12; }
        if (g->colors) { memcpy(p, g->colors + v * 16, 16); p += 16; }
        if (g->uvs) { memcpy(p, g->uvs + v * 8, 8); p += 8; }
    }
    while (cap < nv * 2) cap <<= 1;
    table = malloc(cap * sizeof *table);
    if (!table) goto done;
    for (size_t i = 0; i < cap; ++i) table[i] = 0xFFFFFFFFu;
    for (size_t v = 0; v < nv; ++v) {
        uint64_t h = 1469598103934665603ull;
        for (size_t k = 0; k < row; ++k) { h ^= rows[v * row + k]; h *= 1099511628211ull; }
        size_t slot = (size_t)(h & (cap - 1));
        for (;;) {
            if (table[slot] == 0xFFFFFFFFu) { table[slot] = (uint32_t)v; map[v] = (uint32_t)v; break; }
            if (!memcmp(rows + (size_t)table[slot] * row, rows + v * row, row)) { map[v] = table[slot]; break; }
            slot = (slot + 1) & (cap - 1);
        }
    }
    /* remap triangles to the first copy and drop zero-area ones */
    for (size_t i = 0; i < (size_t)g->ntri * 3; ++i)
        if (g->tris[i] >= nv) goto done;
    uint32_t kept = 0;
    for (uint32_t t = 0; t < g->ntri; ++t) {
        const uint32_t a = map[g->tris[3 * t]], b = map[g->tris[3 * t + 1]], c = map[g->tris[3 * t + 2]];
        if (a == b || b == c || a == c) continue;
        g->tris[3 * kept] = (uint16_t)a; g->tris[3 * kept + 1] = (uint16_t)b; g->tris[3 * kept + 2] = (uint16_t)c;
        ++kept;
    }
    st->degenerate_removed += g->ntri - kept;
    g->ntri = kept;
    used = calloc(nv, 1);
    src = malloc(nv * sizeof *src);
    newidx = malloc(nv * sizeof *newidx);
    if (!used || !src || !newidx) goto done;
    for (size_t i = 0; i < (size_t)kept * 3; ++i) used[g->tris[i]] = 1;
    /* every old vertex index points at its first copy (or is dropped) */
    uint32_t next = 0;
    for (size_t v = 0; v < nv; ++v) newidx[v] = 0xFFFFFFFFu;
    for (size_t v = 0; v < nv; ++v)
        if (map[v] == v && used[v]) { newidx[v] = next; src[next] = (uint32_t)v; ++next; }
    for (size_t v = 0; v < nv; ++v)
        if (map[v] != v) newidx[v] = newidx[map[v]];
    if (next == 0) goto done;
    {
        /* triangles already hold first-copy indices; renumber them (and match groups, which hold old indices) */
        const uint32_t drop = (uint32_t)(nv - next);
        if (geom_gather(g, next, src, newidx) != 0) goto done;
        st->welded_vertices += drop;
    }
    rc = 1;
done:
    free(rows); free(map); free(table); free(src); free(newidx); free(used);
    return rc;
}

static int all_white(const Geom *g) {
    if (!g->has_colors || !g->colors) return 0;
    static const uint8_t one[4] = {0x00, 0x00, 0x80, 0x3F};
    for (size_t i = 0; i < (size_t)g->nv * 4; ++i)
        if (memcmp(g->colors + 4 * i, one, 4)) return 0;
    return g->nv > 0;
}

/* ---- the shader's flags (BSLightingShaderProperty) ----------------------------------------------- */

typedef struct { int ok; uint32_t type, flags1, flags2; size_t flags2_off; int32_t ctrl; } Shader;

static Shader parse_shader(const Nif *h, long block) {
    Shader s = {0, 0, 0, 0, 0, -1};
    if (!is_type(h, block, "BSLightingShaderProperty")) return s;
    const Block *bl = &h->blocks[block];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    s.type = u32(&r);
    i32(&r);
    const uint32_t ne = u32(&r);
    if (ne > 4096) return s;
    skip(&r, (size_t)ne * 4);
    s.ctrl = i32(&r);
    s.flags1 = u32(&r);
    s.flags2_off = r.o;
    s.flags2 = u32(&r);
    s.ok = !r.bad;
    return s;
}

/* Shader types for which the game has plain colourless meshes (so the colourless state is a normal one):
 * default, environment map, glow, face tint, skin tint. */
static int colorless_ok_type(uint32_t type) { return type == 0 || type == 1 || type == 2 || type == 4 || type == 5; }

/* ---- NiSkinPartition ------------------------------------------------------------------------------ */

typedef struct {
    uint32_t nv, nt, nb, ns, nw;
    size_t vmap_off, weights_off, bidx_off, faces_off;
} Part;

/* Walks one NiSkinPartition block, calling back with every partition. Returns 0 when the block parses to
 * exactly its recorded size. */
static int walk_partitions(const Nif *h, long block, Part *out, uint32_t max, uint32_t *count_out) {
    const Block *bl = &h->blocks[block];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    const uint32_t count = u32(&r);
    if (count > 4096) return -1;
    *count_out = count;
    for (uint32_t i = 0; i < count && !r.bad; ++i) {
        Part p;
        memset(&p, 0, sizeof p);
        p.nv = u16(&r); p.nt = u16(&r); p.nb = u16(&r); p.ns = u16(&r); p.nw = u16(&r);
        skip(&r, (size_t)p.nb * 2);
        if (u8(&r)) { p.vmap_off = r.o; skip(&r, (size_t)p.nv * 2); }
        if (u8(&r)) { p.weights_off = r.o; skip(&r, (size_t)p.nv * p.nw * 4); }
        size_t strip_total = 0;
        for (uint32_t j = 0; j < p.ns && !r.bad; ++j) strip_total += u16(&r);
        if (u8(&r)) {
            if (p.ns == 0) { p.faces_off = r.o; skip(&r, (size_t)p.nt * 6); } else skip(&r, strip_total * 2);
        }
        if (u8(&r)) { p.bidx_off = r.o; skip(&r, (size_t)p.nv * p.nw); }
        u16(&r);
        if (r.bad) break;
        if (out && i < max) out[i] = p;
    }
    return r.bad || r.o != r.n ? -1 : 0;
}

/* Reorders one partition in the working copy: triangle order, then (optionally) vertex order. */
static void optimize_partition(uint8_t *w, const Part *p, unsigned targets, SkyrimMeshoptStats *st) {
    ++st->partitions;
    if (p->ns) { ++st->skipped_other; return; }
    if (!p->faces_off || p->nt == 0) return;
    uint16_t *t = malloc((size_t)p->nt * 6 + 2);
    if (!t) { ++st->unreadable; return; }
    read_tris(w + p->faces_off, p->nt, t);
    if (targets & SKYRIM_MESHOPT_PARTITIONS) improve_order(t, p->nt, p->nv, st);
    if ((targets & SKYRIM_MESHOPT_PARTITION_VERTICES) && p->vmap_off && p->nv > 1) {
        uint32_t *newidx = malloc((size_t)p->nv * sizeof *newidx);
        uint8_t *tmp = malloc((size_t)p->nv * (2 + (size_t)p->nw * 5) + 8);
        if (newidx && tmp && first_use_order(t, p->nt, p->nv, newidx) == 0) {
            const size_t nw = p->nw;
            uint8_t *map2 = tmp, *wt = tmp + (size_t)p->nv * 2, *bi = wt + (size_t)p->nv * nw * 4;
            for (uint32_t v = 0; v < p->nv; ++v) {
                const uint32_t d = newidx[v];
                memcpy(map2 + 2 * d, w + p->vmap_off + 2 * (size_t)v, 2);
                if (p->weights_off) memcpy(wt + (size_t)d * nw * 4, w + p->weights_off + (size_t)v * nw * 4, nw * 4);
                if (p->bidx_off) memcpy(bi + (size_t)d * nw, w + p->bidx_off + (size_t)v * nw, nw);
            }
            memcpy(w + p->vmap_off, map2, (size_t)p->nv * 2);
            if (p->weights_off) memcpy(w + p->weights_off, wt, (size_t)p->nv * nw * 4);
            if (p->bidx_off) memcpy(w + p->bidx_off, bi, (size_t)p->nv * nw);
            for (size_t i = 0; i < (size_t)p->nt * 3; ++i) t[i] = (uint16_t)newidx[t[i]];
            ++st->vertex_reordered;
        }
        free(newidx); free(tmp);
    }
    write_tris(w + p->faces_off, p->nt, t);
    free(t);
}

/* ---- one NIF --------------------------------------------------------------------------------------- */

typedef struct { uint8_t *bytes; size_t size; } Rep;

typedef struct { uint32_t start, count; } Range;
static int cmp_range(const void *a, const void *b) {
    const Range *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start;
}

/* Triangle order inside every segment of a segmented shape's data (never across a boundary). */
static void improve_segments(const Nif *h, const Shape *s, Geom *g, SkyrimMeshoptStats *st) {
    Range *r = malloc((s->nseg ? s->nseg : 1) * sizeof *r);
    if (!r) { ++st->unreadable; return; }
    uint32_t k = 0;
    for (uint32_t i = 0; i < s->nseg; ++i) {
        const uint8_t *p = h->b + s->seg_off + 9 * (size_t)i;
        const uint32_t first = get32(p + 1), count = get32(p + 5);
        if (!count) continue;
        if (first % 3 || first / 3 > g->ntri || count > g->ntri - first / 3) { ++st->unreadable; free(r); return; }
        r[k].start = first / 3; r[k].count = count; ++k;
    }
    qsort(r, k, sizeof *r, cmp_range);
    for (uint32_t i = 1; i < k; ++i)
        if (r[i].start < r[i - 1].start + r[i - 1].count) { ++st->unreadable; free(r); return; }
    for (uint32_t i = 0; i < k; ++i) improve_order(g->tris + 3 * (size_t)r[i].start, r[i].count, g->nv, st);
    free(r);
}

static int is_shape_type(const Nif *h, size_t i) { return is_type(h, (long)i, "NiTriShape") || is_type(h, (long)i, "BSSegmentedTriShape"); }

/* ---- merging same-material shapes ------------------------------------------------------------------ */

static int type_name_has(const Nif *h, const char *needle) {
    const size_t m = strlen(needle);
    for (size_t t = 0; t < h->ntypes; ++t)
        for (size_t i = 0; i + m <= h->name_len[t]; ++i)
            if (!memcmp(h->names[t] + i, needle, m)) return 1;
    return 0;
}

/* Files with animation or behaviour data may address shapes by name: never merged. */
static int has_animation(const Nif *h) {
    return type_name_has(h, "Controller") || type_name_has(h, "Interpolator") || type_name_has(h, "Sequence") ||
           type_name_has(h, "Behavior") || type_name_has(h, "Morph") || type_name_has(h, "Particle");
}

typedef struct { size_t cpos, pose_offset; uint32_t count; uint32_t *refs; } Kids;

static int parse_kids(const Nif *h, size_t pi, Kids *k) {
    memset(k, 0, sizeof *k);
    const Block *bl = &h->blocks[pi];
    Rd r = {h->b, bl->off, bl->off + bl->size, 0};
    i32(&r);
    const uint32_t ne = u32(&r);
    if (ne > 4096) return -1;
    skip(&r, (size_t)ne * 4);
    i32(&r);
    u32(&r);
    k->pose_offset = r.o;
    skip(&r, 52);
    i32(&r);
    k->cpos = r.o - bl->off;                 /* relative to the start of the block */
    k->count = u32(&r);
    if (k->count > 100000 || r.bad) return -1;
    k->refs = malloc((k->count ? k->count : 1) * sizeof *k->refs);
    if (!k->refs) return -1;
    for (uint32_t i = 0; i < k->count; ++i) k->refs[i] = u32(&r);
    const uint32_t effects = u32(&r);
    skip(&r, (size_t)effects * 4);
    if (r.bad || r.o != r.n) { free(k->refs); k->refs = NULL; return -1; }
    return 0;
}

static float pose_dot(const float a[3], const float b[3]) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

int skyrim_nif_pose_valid(const SkyrimSkeletonPose *pose) {
    if (!pose || !isfinite(pose->scale) || pose->scale <= 0) return 0;
    const float (*r)[3] = pose->rotation;
    for (unsigned i = 0; i < 3; ++i) {
        if (!isfinite(pose->translation[i])) return 0;
        for (unsigned j = 0; j < 3; ++j)
            if (!isfinite(r[i][j]) || fabsf(r[i][j]) > 1.002f) return 0;
    }
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j <= i; ++j)
            if (fabsf(pose_dot(r[i], r[j]) - (float)(i == j)) > 0.002f) return 0;
    const float cross[3] = {r[0][1]*r[1][2] - r[0][2]*r[1][1], r[0][2]*r[1][0] - r[0][0]*r[1][2],
                            r[0][0]*r[1][1] - r[0][1]*r[1][0]};
    return fabsf(pose_dot(cross, r[2]) - 1.0f) <= 0.002f;
}

static float pose_float(const uint8_t *bytes) {
    _Static_assert(sizeof(float) == sizeof(uint32_t), "NIF uses 32-bit floats");
    uint32_t bits = get32(bytes);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static SkyrimSkeletonPose compose_pose(const SkyrimSkeletonPose *parent, const uint8_t *bytes) {
    if (parent->scale <= 0) return (SkyrimSkeletonPose){0};
    SkyrimSkeletonPose local;
    for (unsigned i = 0; i < 3; ++i)
        local.translation[i] = pose_float(bytes + 4*i);
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 3; ++j)
            local.rotation[i][j] = pose_float(bytes + 12 + 4*(3*i+j));
    local.scale = pose_float(bytes + 48);
    if (!skyrim_nif_pose_valid(&local)) return (SkyrimSkeletonPose){0};

    SkyrimSkeletonPose world;
    world.scale = parent->scale * local.scale;
    for (unsigned i = 0; i < 3; ++i) {
        const float *row = parent->rotation[i];
        world.translation[i] = parent->translation[i] + parent->scale * pose_dot(row, local.translation);
        for (unsigned j = 0; j < 3; ++j)
            world.rotation[i][j] = row[0]*local.rotation[0][j] + row[1]*local.rotation[1][j] +
                                   row[2]*local.rotation[2][j];
    }
    return skyrim_nif_pose_valid(&world) ? world : (SkyrimSkeletonPose){0};
}

int skyrim_classic_skeleton_poses(const uint8_t *bytes, size_t size, const char *const *names,
                                  unsigned count, unsigned *matches, SkyrimSkeletonPose *poses) {
    Nif h;
    unsigned hits[64] = {0};
    if (!bytes || size > 8u * 1024u * 1024u || !names || !count || count > 64 || !matches) return 0;
    for (unsigned i = 0; i < count; ++i) if (!names[i] || !*names[i]) return 0;
    if (nif_header(bytes, size, &h)) return 0;
    int ok = 0;
    uint32_t *queue = NULL;
    uint8_t *seen = NULL;
    const uint8_t **strings = NULL;
    SkyrimSkeletonPose *world = NULL, resolved[64] = {0};
    if (h.nblocks > 4096 || h.strings_count > 8192 || size - h.end_blocks != 8 ||
        get32(bytes + h.end_blocks) != 1) goto end;
    uint32_t root = get32(bytes + h.end_blocks + 4);
    if (!is_type(&h, root, "NiNode") && !is_type(&h, root, "BSFadeNode")) goto end;
    strings = calloc(h.strings_count + 1, sizeof *strings);
    queue = calloc(h.nblocks, sizeof *queue);
    seen = calloc(h.nblocks, sizeof *seen);
    if (!strings || !queue || !seen) goto end;
    size_t pos = h.strings_off;
    for (unsigned i = 0; i < h.strings_count; ++i) {
        strings[i] = bytes + pos;
        pos += 4 + (size_t)get32(strings[i]); /* bounds already checked by nif_header */
    }
    queue[0] = root;
    seen[root] = 1;
    if (poses) {
        world = calloc(h.nblocks, sizeof *world);
        if (world) world[root] = (SkyrimSkeletonPose){.rotation = {{1,0,0},{0,1,0},{0,0,1}}, .scale = 1};
    }
    size_t tail = 1;
    for (size_t head = 0; head < tail; ++head) {
        uint32_t index = queue[head];
        if (!is_type(&h, index, "NiNode") && !is_type(&h, index, "BSFadeNode")) {
            if (is_type(&h, index, "NiTriShape") || is_type(&h, index, "NiTriStrips") ||
                is_type(&h, index, "BSSegmentedTriShape")) continue;
            goto end;
        }
        Kids kids;
        if (parse_kids(&h, index, &kids)) goto end;
        if (world) world[index] = compose_pose(&world[index], bytes + kids.pose_offset);
        uint32_t name = get32(bytes + h.blocks[index].off);
        int valid = name == UINT32_MAX || name < h.strings_count;
        if (valid && name != UINT32_MAX) {
            const uint8_t *entry = strings[name];
            size_t len = get32(entry);
            for (unsigned i = 0; i < count; ++i) {
                if (strlen(names[i]) != len || memcmp(names[i], entry + 4, len)) continue;
                ++hits[i];
                if (world) resolved[i] = hits[i] == 1 ? world[index] : (SkyrimSkeletonPose){0};
            }
        }
        for (unsigned j = 0; valid && j < kids.count; ++j) {
            uint32_t child = kids.refs[j];
            if (child == UINT32_MAX) continue;
            valid = child < h.nblocks && !seen[child];
            if (valid) {
                seen[child] = 1;
                queue[tail++] = child;
                if (world) world[child] = world[index];
            }
        }
        free(kids.refs);
        if (!valid) goto end;
    }
    memcpy(matches, hits, count * sizeof *matches);
    if (poses) memcpy(poses, resolved, count * sizeof *poses);
    ok = 1;
end:
    free(queue);
    free(seen);
    free(strings);
    free(world);
    nif_free(&h);
    return ok;
}

/* Appends b's vertices, triangles and match groups to a (a is untouched when this fails). */
static int geom_append(Geom *a, const Geom *b) {
    if (a->nv + b->nv > 65535u || a->ntri + b->ntri > 65535u || (uint64_t)a->ngroups + b->ngroups > 65535u) return -1;
    uint8_t *src_a[6] = {a->verts, a->normals, a->tan, a->bitan, a->colors, a->uvs};
    const uint8_t *src_b[6] = {b->verts, b->normals, b->tan, b->bitan, b->colors, b->uvs};
    const size_t rows[6] = {12, 12, 12, 12, 16, 8};
    uint8_t *fresh[6] = {0};
    for (int k = 0; k < 6; ++k) {
        if ((src_a[k] != NULL) != (src_b[k] != NULL)) return -1;
        if (!src_a[k]) continue;
        fresh[k] = malloc((size_t)(a->nv + b->nv) * rows[k] + 1);
        if (!fresh[k]) { for (int q = 0; q < k; ++q) free(fresh[q]); return -1; }
        memcpy(fresh[k], src_a[k], (size_t)a->nv * rows[k]);
        memcpy(fresh[k] + (size_t)a->nv * rows[k], src_b[k], (size_t)b->nv * rows[k]);
    }
    uint16_t *tris = malloc((size_t)(a->ntri + b->ntri) * 6 + 2);
    uint32_t *gcount = malloc(((size_t)a->ngroups + b->ngroups + 1) * sizeof *gcount);
    uint16_t **gidx = calloc((size_t)a->ngroups + b->ngroups + 1, sizeof *gidx);
    int ok = tris && gcount && gidx;
    uint32_t made = 0;
    if (ok) {
        memcpy(tris, a->tris, (size_t)a->ntri * 6);
        for (size_t i = 0; i < (size_t)b->ntri * 3; ++i) tris[(size_t)a->ntri * 3 + i] = (uint16_t)(b->tris[i] + a->nv);
        for (uint32_t g = 0; g < a->ngroups; ++g) { gcount[g] = a->gcount[g]; gidx[g] = a->gidx[g]; }
        for (uint32_t g = 0; g < b->ngroups && ok; ++g) {
            gcount[a->ngroups + g] = b->gcount[g];
            gidx[a->ngroups + g] = malloc((size_t)b->gcount[g] * 2 + 2);
            if (!gidx[a->ngroups + g]) { ok = 0; break; }
            for (uint32_t k = 0; k < b->gcount[g]; ++k) gidx[a->ngroups + g][k] = (uint16_t)(b->gidx[g][k] + a->nv);
            ++made;
        }
    }
    if (!ok) {
        for (int k = 0; k < 6; ++k) free(fresh[k]);
        for (uint32_t g = 0; g < made; ++g) free(gidx[a->ngroups + g]);
        free(tris); free(gcount); free(gidx);
        return -1;
    }
    /* bounding sphere (centre xyz + radius, floats): the smallest sphere holding both */
    float ca[4], cb[4];
    memcpy(ca, a->bound, 16); memcpy(cb, b->bound, 16);
    {
        const float dx = cb[0] - ca[0], dy = cb[1] - ca[1], dz = cb[2] - ca[2];
        const float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d + cb[3] <= ca[3]) { /* a already holds b */ }
        else if (d + ca[3] <= cb[3]) memcpy(ca, cb, 16);
        else {
            const float r = (d + ca[3] + cb[3]) * 0.5f, t = (r - ca[3]) / d;
            ca[0] += dx * t; ca[1] += dy * t; ca[2] += dz * t; ca[3] = r;
        }
        memcpy(a->bound, ca, 16);
    }
    uint8_t **dst[6] = {&a->verts, &a->normals, &a->tan, &a->bitan, &a->colors, &a->uvs};
    for (int k = 0; k < 6; ++k) if (fresh[k]) { free(*dst[k]); *dst[k] = fresh[k]; }
    free(a->tris); free(a->gcount);
    free(a->gidx);
    a->tris = tris; a->gcount = gcount; a->gidx = gidx;
    a->nv += b->nv; a->ntri += b->ntri; a->ngroups += b->ngroups;
    return 0;
}

typedef struct {
    const Nif *h;
    const Shape *shapes;
    Geom **kept;
    const uint8_t *eligible;
    const uint8_t *parent_count;
    Rep *rep;
    unsigned targets;
    SkyrimMeshoptStats *st;
} MergeCtx;

static const uint8_t *block_bytes(const MergeCtx *m, int32_t block, size_t *size) {
    if (m->rep[block].bytes) { *size = m->rep[block].size; return m->rep[block].bytes; }
    *size = m->h->blocks[block].size;
    return m->h->b + m->h->blocks[block].off;
}

static int same_material(const MergeCtx *m, const Shape *a, const Shape *b) {
    if (a->alpha != b->alpha || memcmp(m->h->b + a->xform_off, m->h->b + b->xform_off, 56)) return 0;
    size_t na, nb;
    const uint8_t *sa = block_bytes(m, a->shader, &na), *sb = block_bytes(m, b->shader, &nb);
    if (na != nb || memcmp(sa, sb, na)) return 0;
    const Geom *x = m->kept[a->data], *y = m->kept[b->data];
    return x->has_verts == y->has_verts && x->has_normals == y->has_normals && x->tang == y->tang && x->uv == y->uv &&
           x->has_colors == y->has_colors && x->flags == y->flags && x->crc == y->crc && x->keep == y->keep &&
           x->compress == y->compress && x->group == y->group && x->consistency == y->consistency && x->addl == y->addl;
}

static void finish_chunk(const MergeCtx *m, Geom *g, int merged_any) {
    if (!merged_any) return;
    if (m->targets & SKYRIM_MESHOPT_SHAPES) improve_order(g->tris, g->ntri, g->nv, m->st);
    if (m->targets & SKYRIM_MESHOPT_STATIC_VERTICES) geom_renumber_by_use(g);
}

static void merge_pass(MergeCtx *m) {
    const Nif *h = m->h;
    for (size_t pi = 0; pi < h->nblocks; ++pi) {
        if (!is_type(h, (long)pi, "NiNode") && !is_type(h, (long)pi, "BSFadeNode")) continue;
        Kids k;
        if (parse_kids(h, pi, &k) != 0) continue;
        uint32_t *cand = malloc((k.count ? k.count : 1) * sizeof *cand);
        uint8_t *taken = calloc(k.count ? k.count : 1, 1);
        uint32_t *removed = malloc((k.count ? k.count : 1) * sizeof *removed);
        uint32_t n = 0, nrem = 0;
        if (cand && taken && removed) {
            for (uint32_t i = 0; i < k.count; ++i)
                if (k.refs[i] < h->nblocks && m->eligible[k.refs[i]] && m->parent_count[k.refs[i]] == 1) cand[n++] = k.refs[i];
            for (uint32_t i = 0; i < n; ++i) {
                if (taken[i]) continue;
                const Shape *first = &m->shapes[cand[i]];
                Geom *target = m->kept[first->data];
                int merged_any = 0;
                taken[i] = 1;
                for (uint32_t j = i + 1; j < n; ++j) {
                    if (taken[j]) continue;
                    const Shape *other = &m->shapes[cand[j]];
                    if (!same_material(m, first, other)) continue;
                    if (geom_append(target, m->kept[other->data]) != 0) {
                        /* full: close this chunk and let the next shape start a new one */
                        finish_chunk(m, target, merged_any);
                        merged_any = 0;
                        first = other;
                        target = m->kept[other->data];
                        taken[j] = 1;
                        continue;
                    }
                    taken[j] = 1;
                    merged_any = 1;
                    removed[nrem++] = cand[j];
                    ++m->st->merged_shapes;
                }
                finish_chunk(m, target, merged_any);
            }
            if (nrem) {
                const Block *bl = &h->blocks[pi];
                const size_t new_size = bl->size - (size_t)nrem * 4;
                uint8_t *nb = malloc(new_size);
                if (nb) {
                    memcpy(nb, h->b + bl->off, k.cpos);
                    put32(nb + k.cpos, k.count - nrem);
                    size_t at = k.cpos + 4;
                    for (uint32_t i = 0; i < k.count; ++i) {
                        int gone = 0;
                        for (uint32_t q = 0; q < nrem; ++q) if (removed[q] == k.refs[i]) { gone = 1; break; }
                        if (!gone) { put32(nb + at, k.refs[i]); at += 4; }
                    }
                    memcpy(nb + at, h->b + bl->off + k.cpos + 4 + (size_t)k.count * 4, bl->size - (k.cpos + 4 + (size_t)k.count * 4));
                    free(m->rep[pi].bytes);
                    m->rep[pi].bytes = nb; m->rep[pi].size = new_size;
                }
            }
        }
        free(cand); free(taken); free(removed); free(k.refs);
    }
}

/* ---- the driver --------------------------------------------------------------------------------------- */

int skyrim_meshopt_nif_ex(const uint8_t *nif, size_t size, unsigned targets, uint8_t **out, size_t *out_size,
                          SkyrimMeshoptStats *stats) {
    SkyrimMeshoptStats scratch;
    if (!stats) stats = &scratch;
    memset(stats, 0, sizeof *stats);
    if (out) *out = NULL;
    if (out_size) *out_size = 0;
    if (!nif || !out || !out_size || size < 64) return -1;
    Nif h;
    if (nif_header(nif, size, &h) != 0) return -1;
    int rc = 0;
    Shape *shapes = calloc(h.nblocks, sizeof *shapes);
    uint8_t *data_refs = calloc(h.nblocks, 1), *shader_refs = calloc(h.nblocks, 1), *partition_done = calloc(h.nblocks, 1);
    uint8_t *eligible = calloc(h.nblocks, 1), *parent_count = calloc(h.nblocks, 1);
    int32_t *color_shader = malloc(h.nblocks * sizeof *color_shader);
    Geom **kept = calloc(h.nblocks, sizeof *kept);
    Rep *rep = calloc(h.nblocks, sizeof *rep);
    uint8_t *work = dup_bytes(nif, size);
    if (!shapes || !data_refs || !shader_refs || !partition_done || !eligible || !parent_count || !color_shader || !kept || !rep || !work) { rc = -1; goto finish; }
    for (size_t i = 0; i < h.nblocks; ++i) color_shader[i] = -1;
    for (size_t i = 0; i < h.nblocks; ++i) {
        if (!is_shape_type(&h, i)) continue;
        parse_shape(&h, i, &shapes[i]);
        if (!shapes[i].ok) continue;
        if (shapes[i].data >= 0 && (size_t)shapes[i].data < h.nblocks && data_refs[shapes[i].data] < 255) ++data_refs[shapes[i].data];
        if (shapes[i].shader >= 0 && (size_t)shapes[i].shader < h.nblocks && shader_refs[shapes[i].shader] < 255) ++shader_refs[shapes[i].shader];
    }
    const int vertex_ok = !(targets & SKYRIM_MESHOPT_NO_VERTEX_CHANGES);
    const int merge_ok = vertex_ok && (targets & SKYRIM_MESHOPT_MERGE) && !has_animation(&h);
    for (size_t i = 0; i < h.nblocks; ++i) {
        if (!is_shape_type(&h, i)) continue;
        const Shape *s = &shapes[i];
        ++stats->shapes;
        if (!s->ok) { ++stats->unreadable; continue; }
        const int skinned = s->skin >= 0;
        const int want_order = (skinned ? targets & SKYRIM_MESHOPT_SKINNED_SHAPES : targets & SKYRIM_MESHOPT_SHAPES) != 0;
        const int want_partitions = skinned && (targets & (SKYRIM_MESHOPT_PARTITIONS | SKYRIM_MESHOPT_PARTITION_VERTICES));
        const int want_colors = (targets & SKYRIM_MESHOPT_WHITE_COLORS) != 0;
        const int want_static = !skinned && !s->segmented && vertex_ok && s->ctrl == -1 && s->extra == 0 &&
                                (targets & (SKYRIM_MESHOPT_STATIC_VERTICES | SKYRIM_MESHOPT_WELD | SKYRIM_MESHOPT_MERGE));
        if (!want_order && !want_partitions && !want_colors && !want_static) continue;
        /* Only lit shapes, and never alpha-blended ones: the order of blended triangles is visible. */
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
        if (s->data < 0 || (size_t)s->data >= h.nblocks || data_refs[s->data] != 1 || !is_type(&h, s->data, "NiTriShapeData")) { ++stats->skipped_other; continue; }
        if (want_order || want_colors || want_static) {
            const Block *db = &h.blocks[s->data];
            Geom *g = calloc(1, sizeof *g);
            if (!g) { ++stats->unreadable; goto partitions; }
            if (geom_parse(h.b + db->off, db->size, g) != 0) { free(g); ++stats->unreadable; goto partitions; }
            const uint32_t nv0 = g->nv;
            int remove_colors = 0;
            Shader sh = parse_shader(&h, s->shader);
            if (want_colors && g->addl == -1 && all_white(g) && sh.ok && colorless_ok_type(sh.type) && !(sh.flags1 & (1u << 3)) &&
                (sh.flags2 & (1u << 5)) && shader_refs[s->shader] == 1) {
                free(g->colors); g->colors = NULL; g->has_colors = 0; remove_colors = 1;
            }
            const int vertex_work = want_static && g->addl == -1 && g->has_verts;
            if (vertex_work && (targets & SKYRIM_MESHOPT_WELD)) {
                if (geom_weld(g, stats) < 0) { geom_free(g); free(g); ++stats->unreadable; goto partitions; }
            }
            if (want_order) {
                if (s->segmented) improve_segments(&h, s, g, stats);
                else improve_order(g->tris, g->ntri, g->nv, stats);
            }
            if (vertex_work && (targets & SKYRIM_MESHOPT_STATIC_VERTICES)) {
                const int c = geom_renumber_by_use(g);
                if (c < 0) { geom_free(g); free(g); ++stats->unreadable; goto partitions; }
                if (c > 0) ++stats->vertex_reordered;
            }
            if (vertex_work) { stats->vertices_before += nv0; stats->vertices_after += g->nv; }
            if (remove_colors) {
                uint8_t *sb = dup_bytes(h.b + h.blocks[s->shader].off, h.blocks[s->shader].size);
                if (!sb) { geom_free(g); free(g); ++stats->unreadable; goto partitions; }
                put32(sb + (sh.flags2_off - h.blocks[s->shader].off), sh.flags2 & ~(1u << 5));
                rep[s->shader].bytes = sb; rep[s->shader].size = h.blocks[s->shader].size;
                color_shader[s->data] = s->shader;
            }
            kept[s->data] = g;
            if (merge_ok && vertex_work && s->coll == -1 && sh.ok && sh.ctrl == -1) eligible[i] = 1;
        }
    partitions:
        if (want_partitions) {
            if (!is_type(&h, s->skin, "BSDismemberSkinInstance") && !is_type(&h, s->skin, "NiSkinInstance")) { ++stats->skipped_other; continue; }
            const Block *kb = &h.blocks[s->skin];
            Rd r = {h.b, kb->off, kb->off + kb->size, 0};
            i32(&r);
            const int32_t part = i32(&r);
            if (r.bad || !is_type(&h, part, "NiSkinPartition")) { ++stats->skipped_other; continue; }
            if (partition_done[part]) continue;
            partition_done[part] = 1;
            uint32_t count = 0;
            if (walk_partitions(&h, part, NULL, 0, &count) != 0) { ++stats->unreadable; continue; }
            Part *parts = calloc(count ? count : 1, sizeof *parts);
            if (!parts) { ++stats->unreadable; continue; }
            walk_partitions(&h, part, parts, count, &count);
            for (uint32_t k = 0; k < count; ++k) optimize_partition(work, &parts[k], targets, stats);
            free(parts);
        }
    }
    if (merge_ok) {
        /* each shape must have exactly one parent, so removing it from that parent removes it from the scene */
        for (size_t pi = 0; pi < h.nblocks; ++pi) {
            if (!is_type(&h, (long)pi, "NiNode") && !is_type(&h, (long)pi, "BSFadeNode")) continue;
            Kids k;
            if (parse_kids(&h, pi, &k) != 0) continue;
            for (uint32_t i = 0; i < k.count; ++i)
                if (k.refs[i] < h.nblocks && parent_count[k.refs[i]] < 255) ++parent_count[k.refs[i]];
            free(k.refs);
        }
        MergeCtx m = {&h, shapes, kept, eligible, parent_count, rep, targets, stats};
        merge_pass(&m);
    }
    /* write the shape data back (merged or not); a failure undoes the matching shader change */
    for (size_t i = 0; i < h.nblocks; ++i) {
        if (!kept[i]) continue;
        size_t nsize = 0;
        uint8_t *bytes = geom_write(kept[i], &nsize);
        if (!bytes) {
            ++stats->unreadable;
            if (color_shader[i] >= 0) { free(rep[color_shader[i]].bytes); rep[color_shader[i]].bytes = NULL; rep[color_shader[i]].size = 0; }
            continue;
        }
        if (nsize != h.blocks[i].size || memcmp(bytes, h.b + h.blocks[i].off, nsize)) {
            rep[i].bytes = bytes; rep[i].size = nsize;
            if (color_shader[i] >= 0) ++stats->colors_removed;
        } else {
            free(bytes);
            if (color_shader[i] >= 0) { free(rep[color_shader[i]].bytes); rep[color_shader[i]].bytes = NULL; rep[color_shader[i]].size = 0; }
        }
    }
    /* assemble: header (with the new sizes), every block (replaced, edited in the working copy, or original), footer */
    size_t total = h.first_block + (size - h.end_blocks);
    for (size_t i = 0; i < h.nblocks; ++i) total += rep[i].bytes ? rep[i].size : h.blocks[i].size;
    uint8_t *result = malloc(total);
    if (!result) { rc = -1; goto finish; }
    memcpy(result, work, h.first_block);
    size_t pos = h.first_block;
    for (size_t i = 0; i < h.nblocks; ++i) {
        const size_t n = rep[i].bytes ? rep[i].size : h.blocks[i].size;
        memcpy(result + pos, rep[i].bytes ? rep[i].bytes : work + h.blocks[i].off, n);
        put32(result + h.sizes_off + 4 * i, (uint32_t)n);
        pos += n;
    }
    memcpy(result + pos, work + h.end_blocks, size - h.end_blocks);
    *out = result;
    *out_size = total;
finish:
    if (kept) for (size_t i = 0; i < h.nblocks; ++i) if (kept[i]) { geom_free(kept[i]); free(kept[i]); }
    if (rep) for (size_t i = 0; i < h.nblocks; ++i) free(rep[i].bytes);
    free(kept); free(rep); free(shapes); free(data_refs); free(shader_refs); free(partition_done); free(eligible); free(parent_count);
    free(color_shader); free(work);
    nif_free(&h);
    return rc;
}

void skyrim_meshopt_free(void *p) { free(p); }

int skyrim_meshopt_nif(uint8_t *nif, size_t size, unsigned targets, SkyrimMeshoptStats *stats) {
    uint8_t *out = NULL;
    size_t out_size = 0;
    const int rc = skyrim_meshopt_nif_ex(nif, size, targets, &out, &out_size, stats);
    if (rc != 0) return rc;
    if (out_size != size) { skyrim_meshopt_free(out); return -3; }
    memcpy(nif, out, size);
    skyrim_meshopt_free(out);
    return 0;
}
