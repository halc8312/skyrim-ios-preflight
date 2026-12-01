/* SPDX-License-Identifier: GPL-3.0-only */
#include "mesh_opt_verify.h"
#include "mesh_opt_core.h"      /* only the SKYRIM_MESHOPT_* flag values; none of the core's code is used */

#include <stdlib.h>
#include <string.h>

/* ---- tiny readers (independent of the core's) ------------------------------------------------- */

typedef struct { const uint8_t *p; size_t n, o; int bad; } Cur;
static uint32_t rd32(Cur *c) { if (c->o + 4 > c->n) { c->bad = 1; return 0; } const uint8_t *q = c->p + c->o; c->o += 4; return q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24; }
static uint32_t rd16(Cur *c) { if (c->o + 2 > c->n) { c->bad = 1; return 0; } const uint8_t *q = c->p + c->o; c->o += 2; return q[0] | q[1] << 8; }
static uint32_t rd8(Cur *c) { if (c->o + 1 > c->n) { c->bad = 1; return 0; } return c->p[c->o++]; }
static void adv(Cur *c, size_t k) { if (k > c->n - c->o) { c->bad = 1; c->o = c->n; } else c->o += k; }

static uint64_t mix(uint64_t x) { x += 0x9E3779B97F4A7C15ull; x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull; x = (x ^ (x >> 27)) * 0x94D049BB133111EBull; return x ^ (x >> 31); }
static uint64_t fnv(const uint8_t *p, size_t n, uint64_t h) { for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; } return h; }

/* ---- the file layout ---------------------------------------------------------------------------- */

typedef struct { size_t off, size; char type[40]; } VBlock;
typedef struct { size_t nb, first, end, sizes_off; VBlock *b; } VFile;

static void vfree(VFile *f) { free(f->b); f->b = NULL; }

static int vparse(const uint8_t *d, size_t n, VFile *f) {
    memset(f, 0, sizeof *f);
    size_t i = 0;
    while (i < 128 && i < n && d[i] != '\n') ++i;
    if (i >= 100 || i >= n) return -1;
    Cur c = {d, n, i + 1, 0};
    if (rd32(&c) != 0x14020007u || rd8(&c) != 1) return -1;
    const uint32_t user = rd32(&c), nb = rd32(&c), bs = rd32(&c);
    if (c.bad || user != 12 || bs != 83 || nb == 0 || nb > 100000) return -1;
    for (int k = 0; k < 3; ++k) adv(&c, rd8(&c));
    const uint32_t nt = rd16(&c);
    if (c.bad || nt == 0 || nt > 4096) return -1;
    char (*names)[40] = calloc(nt, sizeof *names);
    uint16_t *idx = malloc(nb * sizeof *idx);
    f->b = calloc(nb, sizeof *f->b);
    if (!names || !idx || !f->b) { free(names); free(idx); vfree(f); return -1; }
    int ok = 1;
    for (uint32_t t = 0; t < nt && ok; ++t) {
        const uint32_t len = rd32(&c);
        if (c.bad || len >= 40 || len > c.n - c.o) { ok = 0; break; }
        memcpy(names[t], d + c.o, len);
        adv(&c, len);
    }
    for (uint32_t k = 0; k < nb && ok; ++k) { idx[k] = (uint16_t)(rd16(&c) & 0x7FFF); if (idx[k] >= nt) ok = 0; }
    f->sizes_off = c.o;
    for (uint32_t k = 0; k < nb; ++k) f->b[k].size = rd32(&c);
    const uint32_t ns = rd32(&c);
    rd32(&c);
    if (ns > 1000000) ok = 0;
    for (uint32_t k = 0; ok && k < ns; ++k) adv(&c, rd32(&c));
    const uint32_t ng = rd32(&c);
    if (ng > 1000000) ok = 0;
    adv(&c, (size_t)ng * 4);
    if (c.bad || !ok) { free(names); free(idx); vfree(f); return -1; }
    size_t o = c.o;
    f->first = o;
    for (uint32_t k = 0; k < nb; ++k) {
        f->b[k].off = o;
        if (f->b[k].size > n - o) { free(names); free(idx); vfree(f); return -1; }
        o += f->b[k].size;
        memcpy(f->b[k].type, names[idx[k]], 40);
    }
    f->end = o;
    f->nb = nb;
    free(names); free(idx);
    return 0;
}

static int has_type(const VFile *f, size_t i, const char *t) { return i < f->nb && !strcmp(f->b[i].type, t); }

/* ---- NiTriShapeData viewed as hashes ------------------------------------------------------------- */

typedef struct {
    uint32_t nv, nt, flags, ngroups;
    int has_colors;
    size_t pos, nrm, tan, bit, col, uv, tri;   /* offsets of the arrays (0 = absent) */
    size_t off_flags, off_bound, off_tail;     /* fixed fields compared verbatim: flags+crc+has_normals (7), bounds (16), consistency+additional (6) */
    size_t groups_off;
    const uint8_t *p;
} VData;

static int vdata(const uint8_t *p, size_t n, VData *d) {
    memset(d, 0, sizeof *d);
    d->p = p;
    Cur c = {p, n, 0, 0};
    rd32(&c);
    d->nv = rd16(&c);
    adv(&c, 2);
    const uint32_t hv = rd8(&c);
    if (hv) { d->pos = c.o; adv(&c, (size_t)d->nv * 12); }
    d->off_flags = c.o;                                  /* flags, crc, has_normals follow */
    d->flags = rd16(&c);
    adv(&c, 4);
    const uint32_t hn = rd8(&c);
    if (hn) {
        d->nrm = c.o; adv(&c, (size_t)d->nv * 12);
        if (d->flags & 4096) { d->tan = c.o; adv(&c, (size_t)d->nv * 12); d->bit = c.o; adv(&c, (size_t)d->nv * 12); }
    }
    d->off_bound = c.o;
    adv(&c, 16);
    const uint32_t hc = rd8(&c);
    d->has_colors = (int)hc;
    if (hc) { d->col = c.o; adv(&c, (size_t)d->nv * 16); }
    if (d->flags & 1) { d->uv = c.o; adv(&c, (size_t)d->nv * 8); }
    d->off_tail = c.o;                                   /* consistency u16, additional data i32 */
    adv(&c, 6);
    d->nt = rd16(&c);
    adv(&c, 4);
    if (rd8(&c)) {
        d->tri = c.o;
        adv(&c, (size_t)d->nt * 6);
    } else {
        d->tri = 0;                 /* a shape without a triangle list draws nothing here */
        d->nt = 0;
    }
    d->groups_off = c.o;
    d->ngroups = rd16(&c);
    for (uint32_t g = 0; !c.bad && g < d->ngroups; ++g) adv(&c, (size_t)rd16(&c) * 2);
    if (c.bad || c.o != n) return -1;
    (void)hv;
    return 0;
}

static uint64_t corner(const VData *d, uint32_t v, int with_color) {
    uint64_t h = 1469598103934665603ull;
    if (d->pos) h = fnv(d->p + d->pos + (size_t)v * 12, 12, h);
    if (d->nrm) h = fnv(d->p + d->nrm + (size_t)v * 12, 12, h ^ 0x11);
    if (d->tan) h = fnv(d->p + d->tan + (size_t)v * 12, 12, h ^ 0x22);
    if (d->bit) h = fnv(d->p + d->bit + (size_t)v * 12, 12, h ^ 0x33);
    if (d->uv) h = fnv(d->p + d->uv + (size_t)v * 8, 8, h ^ 0x44);
    if (with_color && d->col) h = fnv(d->p + d->col + (size_t)v * 16, 16, h ^ 0x55);
    return mix(h);
}

/* Order-independent hash of the drawn (non-zero-area) triangles in [lo, lo+count). */
static int tri_hash(const VData *d, uint32_t lo, uint32_t count, int with_color, uint64_t *sum, uint64_t *drawn) {
    uint64_t *ch = malloc((d->nv ? d->nv : 1) * sizeof *ch);
    if (!ch) return -1;
    for (uint32_t v = 0; v < d->nv; ++v) ch[v] = corner(d, v, with_color);
    *sum = 0; *drawn = 0;
    for (uint32_t t = lo; t < lo + count; ++t) {
        const uint8_t *q = d->p + d->tri + (size_t)t * 6;
        const uint32_t a = q[0] | q[1] << 8, b = q[2] | q[3] << 8, c = q[4] | q[5] << 8;
        if (a >= d->nv || b >= d->nv || c >= d->nv) { free(ch); return -1; }
        if (ch[a] == ch[b] || ch[b] == ch[c] || ch[a] == ch[c]) continue;
        *sum += mix(ch[a] ^ mix(ch[b] * 3 ^ mix(ch[c] * 5)));
        ++*drawn;
    }
    free(ch);
    return 0;
}

static int white(const VData *d) {
    if (!d->has_colors) return 0;
    for (size_t i = 0; i < (size_t)d->nv * 4; ++i) {
        const uint8_t *q = d->p + d->col + 4 * i;
        if (q[0] || q[1] || q[2] != 0x80 || q[3] != 0x3F) return 0;
    }
    return d->nv > 0;
}

static int same_arrays(const VData *a, const VData *b) {
    if (a->nv != b->nv) return 0;
    const struct { size_t oa, ob, row; } arr[5] = {{a->pos, b->pos, 12}, {a->nrm, b->nrm, 12}, {a->tan, b->tan, 12}, {a->bit, b->bit, 12}, {a->uv, b->uv, 8}};
    for (int k = 0; k < 5; ++k) {
        if ((arr[k].oa != 0) != (arr[k].ob != 0)) return 0;
        if (arr[k].oa && memcmp(a->p + arr[k].oa, b->p + arr[k].ob, (size_t)a->nv * arr[k].row)) return 0;
    }
    return 1;
}

/* ---- shapes -------------------------------------------------------------------------------------- */

typedef struct { int ok; int32_t data, skin, shader, alpha; uint32_t nseg; size_t seg_off, xform_off; int segmented; } VShape;

static VShape vshape(const uint8_t *d, const VFile *f, size_t i) {
    VShape s;
    memset(&s, 0, sizeof s);
    s.segmented = has_type(f, i, "BSSegmentedTriShape");
    Cur c = {d, f->b[i].off + f->b[i].size, f->b[i].off, 0};
    rd32(&c);
    const uint32_t ne = rd32(&c);
    if (ne > 4096) return s;
    adv(&c, (size_t)ne * 4 + 4);                 /* extra data refs + controller */
    s.xform_off = c.o;
    adv(&c, 4 + 52);                             /* flags + transform */
    adv(&c, 4);                                  /* collision */
    s.data = (int32_t)rd32(&c);
    s.skin = (int32_t)rd32(&c);
    const uint32_t nm = rd32(&c);
    if (nm > 4096) return s;
    adv(&c, (size_t)nm * 8 + 4 + 1);
    s.shader = (int32_t)rd32(&c);
    s.alpha = (int32_t)rd32(&c);
    if (s.segmented) { s.nseg = rd32(&c); s.seg_off = c.o; adv(&c, (size_t)s.nseg * 9); }
    s.ok = !c.bad && c.o == f->b[i].off + f->b[i].size;
    return s;
}

/* ---- skin partitions ----------------------------------------------------------------------------- */

typedef struct { uint32_t nv, nt, nb, ns, nw; size_t vmap, wt, bi, tri, fixed_a, fixed_b; } VPart;

static int vparts(const uint8_t *d, const VBlock *b, VPart **out, uint32_t *count) {
    Cur c = {d, b->off + b->size, b->off, 0};
    *count = rd32(&c);
    if (*count > 4096) return -1;
    *out = calloc(*count ? *count : 1, sizeof **out);
    if (!*out) return -1;
    for (uint32_t i = 0; i < *count && !c.bad; ++i) {
        VPart *p = &(*out)[i];
        p->fixed_a = c.o;
        p->nv = rd16(&c); p->nt = rd16(&c); p->nb = rd16(&c); p->ns = rd16(&c); p->nw = rd16(&c);
        adv(&c, (size_t)p->nb * 2);
        if (rd8(&c)) { p->vmap = c.o; adv(&c, (size_t)p->nv * 2); }
        if (rd8(&c)) { p->wt = c.o; adv(&c, (size_t)p->nv * p->nw * 4); }
        size_t total = 0;
        for (uint32_t k = 0; k < p->ns && !c.bad; ++k) total += rd16(&c);
        if (rd8(&c)) {
            if (p->ns == 0) { p->tri = c.o; adv(&c, (size_t)p->nt * 6); } else adv(&c, total * 2);
        }
        if (rd8(&c)) { p->bi = c.o; adv(&c, (size_t)p->nv * p->nw); }
        rd16(&c);
        p->fixed_b = c.o;
    }
    if (c.bad || c.o != b->off + b->size) { free(*out); *out = NULL; return -1; }
    return 0;
}

/* Hash of a partition's drawn triangles (each corner: vertex-map entry, weights, bone indices). *per_vertex gets
 * an order-independent hash of its vertex data too. */
static uint64_t part_hash(const uint8_t *d, const VPart *p, uint64_t *per_vertex) {
    uint64_t *ch = malloc((p->nv ? p->nv : 1) * sizeof *ch), sum = 0;
    if (!ch) return 0;
    *per_vertex = 0;
    for (uint32_t v = 0; v < p->nv; ++v) {
        uint64_t h = 1469598103934665603ull;
        if (p->vmap) h = fnv(d + p->vmap + (size_t)v * 2, 2, h);
        if (p->wt) h = fnv(d + p->wt + (size_t)v * p->nw * 4, (size_t)p->nw * 4, h ^ 0x66);
        if (p->bi) h = fnv(d + p->bi + (size_t)v * p->nw, p->nw, h ^ 0x77);
        ch[v] = mix(h);
        *per_vertex += ch[v];
    }
    for (uint32_t t = 0; t < p->nt && p->tri; ++t) {
        const uint8_t *q = d + p->tri + (size_t)t * 6;
        const uint32_t a = q[0] | q[1] << 8, b = q[2] | q[3] << 8, c = q[4] | q[5] << 8;
        if (a >= p->nv || b >= p->nv || c >= p->nv) { free(ch); return 0; }
        sum += mix(ch[a] ^ mix(ch[b] * 3 ^ mix(ch[c] * 5)));
    }
    free(ch);
    return sum ? sum : 1;
}

/* ---- merging ------------------------------------------------------------------------------------- */

typedef struct { uint32_t parent; uint64_t key, sum_nc, sum_c; uint64_t drawn; int colored; } Entry;
static int cmp_entry(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    if (x->parent != y->parent) return x->parent < y->parent ? -1 : 1;
    return x->key < y->key ? -1 : x->key > y->key;
}

/* Collects one entry per (parent, material/transform key) over the parent's current children. */
static int collect(const uint8_t *d, const VFile *f, Entry **out, size_t *count) {
    size_t cap = 64, n = 0;
    Entry *e = malloc(cap * sizeof *e);
    if (!e) return -1;
    for (size_t pi = 0; pi < f->nb; ++pi) {
        if (!has_type(f, pi, "NiNode") && !has_type(f, pi, "BSFadeNode")) continue;
        Cur c = {d, f->b[pi].off + f->b[pi].size, f->b[pi].off, 0};
        rd32(&c);
        adv(&c, (size_t)rd32(&c) * 4 + 4 + 4 + 52 + 4);
        const uint32_t nch = rd32(&c);
        if (c.bad || nch > 100000) { free(e); return -1; }
        for (uint32_t k = 0; k < nch; ++k) {
            const uint32_t ref = rd32(&c);
            if (c.bad) { free(e); return -1; }
            if (ref >= f->nb || !has_type(f, ref, "NiTriShape")) continue;
            VShape s = vshape(d, f, ref);
            if (!s.ok || s.data < 0 || (size_t)s.data >= f->nb || !has_type(f, (size_t)s.data, "NiTriShapeData")) continue;
            VData vd;
            if (vdata(d + f->b[s.data].off, f->b[s.data].size, &vd) != 0) { free(e); return -1; }
            uint64_t key = fnv(d + s.xform_off, 56, 1469598103934665603ull);
            key = mix(key ^ (uint64_t)(uint32_t)s.alpha) ^ mix((uint64_t)(uint32_t)s.skin + 77);
            if (s.shader >= 0 && (size_t)s.shader < f->nb) {
                /* the shader bytes with the vertex-colour flag masked (it is checked on its own) */
                const uint8_t *sb = d + f->b[s.shader].off; size_t sn = f->b[s.shader].size;
                uint64_t h = 1469598103934665603ull;
                Cur sc = {sb, sn, 0, 0}; rd32(&sc); rd32(&sc); adv(&sc, (size_t)rd32(&sc) * 4 + 4 + 4);
                const size_t f2 = sc.o;
                for (size_t q = 0; q < sn; ++q) { uint8_t byte = sb[q]; if (q == f2) byte &= (uint8_t)~(1u << 5); h ^= byte; h *= 1099511628211ull; }
                key = mix(key ^ h);
            }
            uint64_t sn_, dn, sc_, dc;
            if (tri_hash(&vd, 0, vd.nt, 0, &sn_, &dn) != 0 || tri_hash(&vd, 0, vd.nt, 1, &sc_, &dc) != 0) { free(e); return -1; }
            if (n == cap) { cap *= 2; Entry *g = realloc(e, cap * sizeof *e); if (!g) { free(e); return -1; } e = g; }
            e[n].parent = (uint32_t)pi; e[n].key = key; e[n].sum_nc = sn_; e[n].sum_c = sc_; e[n].drawn = dn; e[n].colored = vd.has_colors;
            ++n;
        }
    }
    qsort(e, n, sizeof *e, cmp_entry);
    /* fold equal (parent, key) runs */
    size_t w = 0;
    for (size_t i = 0; i < n; ++i) {
        if (w && e[w - 1].parent == e[i].parent && e[w - 1].key == e[i].key) {
            e[w - 1].sum_nc += e[i].sum_nc; e[w - 1].sum_c += e[i].sum_c; e[w - 1].drawn += e[i].drawn; e[w - 1].colored &= e[i].colored;
        } else e[w++] = e[i];
    }
    *out = e; *count = w;
    return 0;
}

/* ---- the check ----------------------------------------------------------------------------------- */

#define FAIL(msg) do { *why = (msg); rc = 1; goto done; } while (0)

int skyrim_meshopt_verify(const uint8_t *orig, size_t osz, const uint8_t *opt, size_t nsz, unsigned targets, const char **why) {
    const char *ignore;
    if (!why) why = &ignore;
    *why = "";
    VFile fo, fn;
    int rc = 0;
    memset(&fo, 0, sizeof fo); memset(&fn, 0, sizeof fn);
    uint8_t *cleared_shader = NULL;          /* per block: 1 when this shader's colour flag was cleared */
    uint8_t *dropped_data = NULL;            /* per block: 1 when this data block dropped its colours */
    uint8_t *merge_target = NULL;
    if (vparse(orig, osz, &fo) != 0) { *why = "original is not a Skyrim LE NIF"; return 2; }
    if (vparse(opt, nsz, &fn) != 0) { vfree(&fo); *why = "result is not a Skyrim LE NIF"; return 2; }
    if (fo.nb != fn.nb || fo.first != fn.first) FAIL("block count or header size changed");
    for (size_t i = 0; i < fo.nb; ++i)
        if (strcmp(fo.b[i].type, fn.b[i].type)) FAIL("a block type changed");
    /* header and footer */
    if (fn.sizes_off != fo.sizes_off) FAIL("size table moved");
    for (size_t i = 0; i < fo.first; ++i) {
        const int in_table = i >= fo.sizes_off && i < fo.sizes_off + 4 * fo.nb;
        if (!in_table && orig[i] != opt[i]) FAIL("header differs outside the size table");
    }
    if (nsz - fn.end != osz - fo.end || memcmp(orig + fo.end, opt + fn.end, osz - fo.end)) FAIL("footer differs");
    cleared_shader = calloc(fo.nb, 1); dropped_data = calloc(fo.nb, 1); merge_target = calloc(fo.nb, 1);
    if (!cleared_shader || !dropped_data || !merge_target) FAIL("out of memory");
    /* shape links in the original: data -> (skin, segment table) */
    int32_t *skin_of = malloc(fo.nb * sizeof *skin_of), *shader_of = malloc(fo.nb * sizeof *shader_of);
    VShape *seg_of = calloc(fo.nb, sizeof *seg_of);
    if (!skin_of || !shader_of || !seg_of) { free(skin_of); free(shader_of); free(seg_of); FAIL("out of memory"); }
    for (size_t i = 0; i < fo.nb; ++i) { skin_of[i] = -2; shader_of[i] = -2; }
    uint8_t *shader_users = calloc(fo.nb, 1);
    for (size_t i = 0; i < fo.nb; ++i) {
        if (!has_type(&fo, i, "NiTriShape") && !has_type(&fo, i, "BSSegmentedTriShape")) continue;
        VShape s = vshape(orig, &fo, i);
        if (!s.ok || s.data < 0 || (size_t)s.data >= fo.nb) continue;
        skin_of[s.data] = s.skin;
        shader_of[s.data] = s.shader;
        seg_of[s.data] = s;
        if (s.shader >= 0 && (size_t)s.shader < fo.nb && shader_users) { if (shader_users[s.shader] < 255) ++shader_users[s.shader]; }
    }
    const int preserve_vertices = (targets & SKYRIM_MESHOPT_NO_VERTEX_CHANGES) != 0;
    const int merged = !preserve_vertices && (targets & SKYRIM_MESHOPT_MERGE);
    /* the shapes under a parent whose child list changed may have been merged */
    uint8_t *maybe_target = calloc(fo.nb, 1);
    if (!maybe_target) FAIL("out of memory");
    for (size_t pi = 0; merged && pi < fo.nb; ++pi) {
        if (!has_type(&fo, pi, "NiNode") && !has_type(&fo, pi, "BSFadeNode")) continue;
        if (fo.b[pi].size == fn.b[pi].size && !memcmp(orig + fo.b[pi].off, opt + fn.b[pi].off, fo.b[pi].size)) continue;
        Cur c = {orig, fo.b[pi].off + fo.b[pi].size, fo.b[pi].off, 0};
        rd32(&c);
        adv(&c, (size_t)rd32(&c) * 4 + 4 + 4 + 52 + 4);
        const uint32_t nch = rd32(&c);
        for (uint32_t k = 0; k < nch && !c.bad; ++k) {
            const uint32_t ref = rd32(&c);
            if (ref >= fo.nb || !has_type(&fo, ref, "NiTriShape")) continue;
            const VShape s = vshape(orig, &fo, ref);
            if (s.ok && s.data >= 0 && (size_t)s.data < fo.nb) maybe_target[s.data] = 1;
        }
    }
    for (size_t i = 0; i < fo.nb && !rc; ++i) {
        if (fo.b[i].size == fn.b[i].size && !memcmp(orig + fo.b[i].off, opt + fn.b[i].off, fo.b[i].size)) continue;
        const char *t = fo.b[i].type;
        if (!strcmp(t, "NiTriShapeData")) {
            VData a, b;
            if (vdata(orig + fo.b[i].off, fo.b[i].size, &a) || vdata(opt + fn.b[i].off, fn.b[i].size, &b)) { *why = "a shape data block does not parse"; rc = 1; break; }
            if (merged && maybe_target[i] && skin_of[i] == -1 && !seg_of[i].segmented) {
                /* a shape that took part in a merge: its triangles are judged per (parent, material) below; here only the colour rule */
                if (memcmp(orig + fo.b[i].off, opt + fn.b[i].off, 4) || a.flags != b.flags) { *why = "merged shape data header changed"; rc = 1; break; }
                if (a.has_colors && !b.has_colors) {
                    if (!white(&a)) { *why = "dropped colours were not all white"; rc = 1; break; }
                    if (shader_of[i] < 0 || (size_t)shader_of[i] >= fo.nb || !shader_users || shader_users[shader_of[i]] != 1) { *why = "colours dropped from a shape with a shared or unknown shader"; rc = 1; break; }
                    cleared_shader[shader_of[i]] |= 2;
                } else if (!a.has_colors && b.has_colors) { *why = "colours appeared"; rc = 1; break; }
                merge_target[i] = 1;
                continue;
            }
            /* fixed header fields: group id, keep, compress, has_verts (the vertex count may change); flags/crc/has_normals; bounds; consistency/additional */
            const uint8_t *oa = orig + fo.b[i].off, *ob = opt + fn.b[i].off;
            if (memcmp(oa, ob, 4) || memcmp(oa + 6, ob + 6, 3)) { *why = "shape data header fields changed"; rc = 1; break; }
            if (memcmp(oa + a.off_flags, ob + b.off_flags, 7)) { *why = "shape data flags changed"; rc = 1; break; }
            if (memcmp(oa + a.off_bound, ob + b.off_bound, 16)) { *why = "shape bounds changed"; rc = 1; break; }
            if (memcmp(oa + a.off_tail, ob + b.off_tail, 6)) { *why = "shape data consistency fields changed"; rc = 1; break; }
            if (a.ngroups != b.ngroups) { *why = "match groups changed"; rc = 1; break; }
            if ((a.nrm != 0) != (b.nrm != 0) || (a.tan != 0) != (b.tan != 0) || (a.uv != 0) != (b.uv != 0) || (a.pos != 0) != (b.pos != 0)) { *why = "vertex layout changed"; rc = 1; break; }
            int with_color = 1;
            if (a.has_colors && !b.has_colors) {
                if (!white(&a)) { *why = "dropped colours were not all white"; rc = 1; break; }
                if (skin_of[i] == -2 || shader_of[i] < 0 || (size_t)shader_of[i] >= fo.nb || !shader_users || shader_users[shader_of[i]] != 1) { *why = "colours dropped from a shape with a shared or unknown shader"; rc = 1; break; }
                dropped_data[i] = 1; with_color = 0;
                cleared_shader[shader_of[i]] |= 2;      /* expected: the shader must show the cleared flag */
            } else if (!a.has_colors && b.has_colors) { *why = "colours appeared"; rc = 1; break; }
            if (seg_of[i].segmented) {
                if (!same_arrays(&a, &b) || a.nt != b.nt || (a.has_colors && b.has_colors && memcmp(orig + fo.b[i].off + a.col, opt + fn.b[i].off + b.col, (size_t)a.nv * 16))) { *why = "a segmented shape's vertices changed"; rc = 1; break; }
                uint8_t *inside = calloc(a.nt ? a.nt : 1, 1);
                if (!inside) { *why = "out of memory"; rc = 1; break; }
                for (uint32_t s = 0; s < seg_of[i].nseg && !rc; ++s) {
                    const uint8_t *q = orig + seg_of[i].seg_off + 9 * (size_t)s;
                    const uint32_t first = q[1] | q[2] << 8 | q[3] << 16 | (uint32_t)q[4] << 24, count = q[5] | q[6] << 8 | q[7] << 16 | (uint32_t)q[8] << 24;
                    if (!count) continue;
                    if (first % 3 || first / 3 > a.nt || count > a.nt - first / 3) { *why = "bad segment table"; rc = 1; break; }
                    uint64_t sa, da, sb, db;
                    if (tri_hash(&a, first / 3, count, 1, &sa, &da) || tri_hash(&b, first / 3, count, 1, &sb, &db) || sa != sb || da != db) { *why = "triangles crossed a segment boundary"; rc = 1; break; }
                    for (uint32_t k = first / 3; k < first / 3 + count; ++k) inside[k] = 1;
                }
                for (uint32_t k = 0; !rc && k < a.nt; ++k)
                    if (!inside[k] && memcmp(orig + fo.b[i].off + a.tri + (size_t)k * 6, opt + fn.b[i].off + b.tri + (size_t)k * 6, 6)) { *why = "a triangle outside the segments moved"; rc = 1; }
                free(inside);
                continue;
            }
            if (skin_of[i] >= 0 || preserve_vertices) {
                if (!same_arrays(&a, &b)) { *why = "protected vertex numbers changed"; rc = 1; break; }
                if (a.has_colors && b.has_colors && memcmp(orig + fo.b[i].off + a.col, opt + fn.b[i].off + b.col, (size_t)a.nv * 16)) { *why = "a skinned shape's colours changed"; rc = 1; break; }
            }
            uint64_t sa, da, sb, db;
            if (tri_hash(&a, 0, a.nt, with_color, &sa, &da) || tri_hash(&b, 0, b.nt, with_color, &sb, &db)) { *why = "triangle indices out of range"; rc = 1; break; }
            if (sa != sb || da != db) { *why = "the drawn triangles are not the same"; rc = 1; break; }
        } else if (!strcmp(t, "NiSkinPartition")) {
            VPart *pa = NULL, *pb = NULL;
            uint32_t ca = 0, cb = 0;
            if (vparts(orig, &fo.b[i], &pa, &ca) || vparts(opt, &fn.b[i], &pb, &cb) || ca != cb) { free(pa); free(pb); *why = "a partition block does not parse"; rc = 1; break; }
            for (uint32_t k = 0; k < ca && !rc; ++k) {
                if (pa[k].nv != pb[k].nv || pa[k].nt != pb[k].nt || pa[k].nb != pb[k].nb || pa[k].ns != pb[k].ns || pa[k].nw != pb[k].nw ||
                    (pa[k].vmap != 0) != (pb[k].vmap != 0) || (pa[k].wt != 0) != (pb[k].wt != 0) || (pa[k].bi != 0) != (pb[k].bi != 0) || (pa[k].tri != 0) != (pb[k].tri != 0)) { *why = "a partition's shape changed"; rc = 1; break; }
                if (!pa[k].tri) {
                    if (memcmp(orig + pa[k].fixed_a, opt + pb[k].fixed_a, pa[k].fixed_b - pa[k].fixed_a)) { *why = "a stripped partition changed"; rc = 1; }
                    continue;
                }
                uint64_t va, vb;
                const uint64_t ha = part_hash(orig, &pa[k], &va), hb = part_hash(opt, &pb[k], &vb);
                if (!ha || ha != hb || va != vb) { *why = "a partition's drawn triangles are not the same"; rc = 1; break; }
                /* bones list and the flag bytes between the arrays are compared as the bytes outside the arrays */
                const size_t bones = pa[k].fixed_a + 10;
                if (memcmp(orig + bones, opt + pb[k].fixed_a + 10, (size_t)pa[k].nb * 2)) { *why = "a partition's bones changed"; rc = 1; break; }
            }
            free(pa); free(pb);
        } else if (!strcmp(t, "BSLightingShaderProperty")) {
            if (fo.b[i].size != fn.b[i].size) { *why = "a shader changed size"; rc = 1; break; }
            Cur c = {orig, fo.b[i].off + fo.b[i].size, fo.b[i].off, 0};
            const uint32_t type = rd32(&c);
            rd32(&c);
            adv(&c, (size_t)rd32(&c) * 4 + 4);
            const uint32_t flags1 = rd32(&c);
            const size_t at = c.o - fo.b[i].off;
            const uint32_t f2o = rd32(&c);
            if (c.bad) { *why = "a shader header is truncated"; rc = 1; break; }
            const uint32_t f2n = (uint32_t)(opt[fn.b[i].off + at] | opt[fn.b[i].off + at + 1] << 8 | opt[fn.b[i].off + at + 2] << 16 | (uint32_t)opt[fn.b[i].off + at + 3] << 24);
            for (size_t q = 0; q < fo.b[i].size; ++q)
                if ((q < at || q >= at + 4) && orig[fo.b[i].off + q] != opt[fn.b[i].off + q]) { *why = "a shader changed beyond its vertex-colour flag"; rc = 1; break; }
            if (rc) break;
            if (!(f2o & (1u << 5)) || f2n != (f2o & ~(1u << 5)) || (flags1 & (1u << 3)) || !(type == 0 || type == 1 || type == 2 || type == 4 || type == 5)) { *why = "a shader's vertex-colour flag was cleared for the wrong reason"; rc = 1; break; }
            cleared_shader[i] |= 1;                                /* cleared; must be matched by a dropped colour array */
        } else if (merged && (!strcmp(t, "NiNode") || !strcmp(t, "BSFadeNode"))) {
            continue;       /* checked through the per-parent triangle sets below */
        } else {
            *why = "a block changed that may not change";
            rc = 1;
        }
    }
    /* a cleared shader must belong to a shape that dropped its colours, and the other way round */
    for (size_t i = 0; i < fo.nb && !rc; ++i)
        if (cleared_shader[i] == 1 || cleared_shader[i] == 2) { *why = "vertex-colour flag and colour array do not match"; rc = 1; }
    if (!rc && merged) {
        Entry *eo = NULL, *en = NULL;
        size_t no = 0, nn = 0;
        if (collect(orig, &fo, &eo, &no) || collect(opt, &fn, &en, &nn)) { free(eo); free(en); *why = "a parent or shape does not parse"; rc = 1; }
        else {
            if (no != nn) { *why = "the set of (parent, material) groups changed"; rc = 1; }
            for (size_t k = 0; !rc && k < no; ++k) {
                if (eo[k].parent != en[k].parent || eo[k].key != en[k].key || eo[k].sum_nc != en[k].sum_nc || eo[k].drawn != en[k].drawn ||
                    (en[k].colored && eo[k].sum_c != en[k].sum_c)) { *why = "the triangles drawn per parent and material are not the same"; rc = 1; }
            }
            free(eo); free(en);
        }
    }
    free(skin_of); free(shader_of); free(seg_of); free(shader_users); free(maybe_target);
done:
    free(cleared_shader); free(dropped_data); free(merge_target);
    vfree(&fo); vfree(&fn);
    return rc;
}
