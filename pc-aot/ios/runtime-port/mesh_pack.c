/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "mesh_pack.h"

#include "bsa_classic.h"
#include "mesh_opt_core.h"
#include "mesh_opt_verify.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { const char *name; size_t archive, index; } Item;

static int cmp_item_name(const void *a, const void *b) {
    const Item *x = a, *y = b;
    const int c = strcmp(x->name, y->name);
    if (c) return c;
    return x->archive < y->archive ? -1 : x->archive > y->archive;        /* the highest archive sorts last */
}

static int ends_with(const char *s, const char *suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

/* All .nif / .bto / .tri entries, later archives replacing earlier ones. */
static int collect(const SkyrimBsa *const *bsa, size_t narchives, Item **out, size_t *count) {
    size_t cap = 1024, n = 0;
    Item *all = malloc(cap * sizeof *all);
    if (!all) return -1;
    for (size_t a = 0; a < narchives; ++a)
        for (size_t i = 0; i < skyrim_bsa_count(bsa[a]); ++i) {
            const char *nm = skyrim_bsa_name(bsa[a], i);
            if (!nm || !(ends_with(nm, ".nif") || ends_with(nm, ".bto") || ends_with(nm, ".tri"))) continue;
            if (n == cap) { cap *= 2; Item *g = realloc(all, cap * sizeof *all); if (!g) { free(all); return -1; } all = g; }
            all[n].name = nm; all[n].archive = a; all[n].index = i; ++n;
        }
    qsort(all, n, sizeof *all, cmp_item_name);
    size_t w = 0;
    for (size_t i = 0; i < n; ++i) {
        if (i + 1 < n && !strcmp(all[i].name, all[i + 1].name)) continue;      /* a later archive has this path */
        all[w++] = all[i];
    }
    *out = all; *count = w;
    return 0;
}

static int open_all(const char *const *paths, size_t n, SkyrimBsa ***out) {
    SkyrimBsa **b = calloc(n ? n : 1, sizeof *b);
    if (!b) return -1;
    for (size_t i = 0; i < n; ++i)
        if (skyrim_bsa_open(paths[i], &b[i]) != 0) {
            for (size_t k = 0; k < i; ++k) skyrim_bsa_close(b[k]);
            free(b);
            return -2;
        }
    *out = b;
    return 0;
}

static void close_all(SkyrimBsa **b, size_t n) { for (size_t i = 0; i < n; ++i) skyrim_bsa_close(b[i]); free(b); }

uint64_t skyrim_meshpack_estimate(const char *const *archives, size_t narchives) {
    SkyrimBsa **bsa;
    if (open_all(archives, narchives, &bsa) != 0) return 0;
    Item *items; size_t count;
    uint64_t total = 0;
    if (collect((const SkyrimBsa *const *)bsa, narchives, &items, &count) == 0) {
        for (size_t i = 0; i < count; ++i)
            if (!ends_with(items[i].name, ".tri")) total += skyrim_bsa_unpacked_size(bsa[items[i].archive], items[i].index);
        free(items);
    }
    close_all(bsa, narchives);
    return total;
}

/* ---- progress file ------------------------------------------------------------------------------ */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

typedef struct {
    char *path;
    int written;
} Finished;

static int compare_finished(const void *a, const void *b) {
    return strcmp(((const Finished *)a)->path, ((const Finished *)b)->path);
}

static Finished *load_state(const char *path, size_t *count) {
    *count = 0;
    if (!path) return NULL;
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t cap = 256, n = 0;
    Finished *lines = malloc(cap * sizeof *lines);
    char buf[2048];
    while (lines && fgets(buf, sizeof buf, f)) {
        char *tab = strchr(buf, '\t');
        if (!tab) continue;
        int written = !strcmp(tab + 1, "written\n");
        /* Retry file errors and lines interrupted before they were recorded. */
        if (!written && strcmp(tab + 1, "unchanged\n") && strcmp(tab + 1, "rejected\n")) continue;
        *tab = 0;
        if (n == cap) {
            cap *= 2;
            Finished *grown = realloc(lines, cap * sizeof *lines);
            if (!grown) break;
            lines = grown;
        }
        char *name = strdup(buf);
        if (name) lines[n++] = (Finished){name, written};
    }
    fclose(f);
    if (lines) qsort(lines, n, sizeof *lines, compare_finished);
    *count = n;
    return lines;
}

/* ---- the job -------------------------------------------------------------------------------------- */

typedef struct {
    const SkyrimMeshPack *job;
    SkyrimBsa **bsa;
    Item *items;
    size_t count, next, done;
    char **tri_stems;               /* sorted ".tri" names without the extension */
    size_t ntri;
    Finished *resumed;              /* sorted paths finished by an earlier run */
    size_t nresumed;
    pthread_mutex_t lock;
    FILE *state;
    int stop, setup_error;
    SkyrimMeshPackResult *res;
} Ctx;

static int mkdirs(const char *dir) {
    char tmp[4096];
    if (strlen(dir) >= sizeof tmp) return -1;
    strcpy(tmp, dir);
    for (char *p = tmp + 1; *p; ++p)
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) && errno != EEXIST) return -1;
            *p = '/';
        }
    return mkdir(tmp, 0755) && errno != EEXIST ? -1 : 0;
}

static int write_file(const char *root, const char *rel, const uint8_t *data, size_t n) {
    char path[4096], tmp[4200];
    if (snprintf(path, sizeof path, "%s/%s", root, rel) >= (int)sizeof path) return -1;
    char *slash = strrchr(path, '/');
    if (slash) { *slash = 0; if (mkdirs(path)) return -1; *slash = '/'; }
    snprintf(tmp, sizeof tmp, "%s.part", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    size_t at = 0;
    while (at < n) {
        const ssize_t w = write(fd, data + at, n - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); unlink(tmp); return -1; }
        at += (size_t)w;
    }
    if (close(fd) || rename(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}

static int in_sorted(char *const *list, size_t n, const char *key) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const int c = strcmp(list[mid], key);
        if (!c) return 1;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return 0;
}

static int already_finished(const Ctx *c, const char *path) {
    Finished key = {(char *)path, 0};
    if (!c->nresumed) return 0;
    const Finished *entry = bsearch(&key, c->resumed, c->nresumed, sizeof *entry, compare_finished);
    if (!entry) return 0;
    if (!entry->written) return 1;
    char output[4096];
    struct stat st;
    int length = snprintf(output, sizeof output, "%s/%s", c->job->out_dir, path);
    return length >= 0 && (size_t)length < sizeof output &&
        !lstat(output, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
}

static void record(Ctx *c, const char *path, const char *status) {
    if (!c->state) return;
    fprintf(c->state, "%s\t%s\n", path, status);
    if (c->done % 64 == 0) { fflush(c->state); fsync(fileno(c->state)); }
}

static void *worker(void *arg) {
    Ctx *c = arg;
    for (;;) {
        pthread_mutex_lock(&c->lock);
        const size_t i = c->next < c->count && !c->stop ? c->next++ : (size_t)-1;
        pthread_mutex_unlock(&c->lock);
        if (i == (size_t)-1) return NULL;
        const Item *it = &c->items[i];
        const char *status = "unchanged", *reason = "read";
        int is_resumed = already_finished(c, it->name), write_error = 0;
        uint64_t written_bytes = 0;
        SkyrimMeshoptStats st;
        memset(&st, 0, sizeof st);
        if (!is_resumed) {
            uint8_t *orig = NULL, *opt = NULL;
            size_t on = 0, nn = 0;
            if (skyrim_bsa_read(c->bsa[it->archive], it->index, &orig, &on) != 0) status = "unreadable";
            else {
                const int bto = ends_with(it->name, ".bto");
                unsigned targets = bto ? c->job->bto_targets : c->job->nif_targets;
                char stem[2048];
                snprintf(stem, sizeof stem, "%s", it->name);
                stem[strlen(stem) - 4] = 0;
                if (in_sorted(c->tri_stems, c->ntri, stem) || !strncmp(it->name, "meshes/actors/character/", 24)) targets |= SKYRIM_MESHOPT_NO_VERTEX_CHANGES;
                if (skyrim_meshopt_nif_ex(orig, on, targets, &opt, &nn, &st) != 0) status = "unreadable";
                else if (nn == on && !memcmp(orig, opt, on)) status = "unchanged";
                else {
                    const char *why = "";
                    if (skyrim_meshopt_verify(orig, on, opt, nn, targets, &why) != 0) { status = "rejected"; reason = "verify"; }
                    else if (write_file(c->job->out_dir, it->name, opt, nn) != 0) {
                        status = "unreadable";
                        reason = "write";
                        write_error = 1;
                    }
                    else { status = "written"; written_bytes = nn; }
                }
            }
            free(orig);
            skyrim_meshopt_free(opt);
        }
        if (!is_resumed && (!strcmp(status, "rejected") || !strcmp(status, "unreadable"))) {
            /* the path is not logged, only a hash of it */
            uint64_t h = 1469598103934665603ull;
            for (const char *q = it->name; *q; ++q) { h ^= (unsigned char)*q; h *= 1099511628211ull; }
            fprintf(stderr, "IOS_MESHOPT reject hash=%016llx reason=%s\n", (unsigned long long)h, reason);
        }
        pthread_mutex_lock(&c->lock);
        ++c->done;
        SkyrimMeshPackResult *r = c->res;
        r->done = c->done;
        if (is_resumed) ++r->resumed;
        else if (!strcmp(status, "written")) { ++r->written; r->bytes_written += written_bytes; }
        else if (!strcmp(status, "unchanged")) ++r->unchanged;
        else if (!strcmp(status, "rejected")) ++r->rejected;
        else ++r->unreadable;
        r->triangles += st.triangles; r->acmr_before += st.acmr_before; r->acmr_after += st.acmr_after;
        if (write_error) c->stop = c->setup_error = 1;
        else if (!is_resumed) record(c, it->name, status);
        if (c->job->progress && c->job->progress(c->job->ctx, c->done, c->count, it->name)) c->stop = r->cancelled = 1;
        pthread_mutex_unlock(&c->lock);
    }
}

int skyrim_meshpack_run(const SkyrimMeshPack *job, SkyrimMeshPackResult *result) {
    SkyrimMeshPackResult scratch;
    if (!result) result = &scratch;
    memset(result, 0, sizeof *result);
    if (!job || !job->archives || !job->narchives || !job->out_dir) return -1;
    Ctx c;
    memset(&c, 0, sizeof c);
    c.job = job; c.res = result;
    if (open_all(job->archives, job->narchives, &c.bsa) != 0) return -2;
    Item *items = NULL; size_t count = 0;
    if (collect((const SkyrimBsa *const *)c.bsa, job->narchives, &items, &count) != 0) { close_all(c.bsa, job->narchives); return -3; }
    if (mkdirs(job->out_dir)) { free(items); close_all(c.bsa, job->narchives); return -4; }
    /* the work list: .nif and .bto (the .tri names only mark heads whose vertex numbers must stay) */
    Item *work = malloc((count ? count : 1) * sizeof *work);
    char **tri = malloc((count ? count : 1) * sizeof *tri);
    size_t nwork = 0, ntri = 0;
    if (!work || !tri) { free(items); free(work); free(tri); close_all(c.bsa, job->narchives); return -3; }
    for (size_t i = 0; i < count; ++i) {
        if (ends_with(items[i].name, ".tri")) {
            char *s = strdup(items[i].name);
            if (s) { s[strlen(s) - 4] = 0; tri[ntri++] = s; }
        } else work[nwork++] = items[i];
    }
    qsort(tri, ntri, sizeof *tri, cmp_str);
    c.items = work; c.count = nwork; c.tri_stems = tri; c.ntri = ntri;
    result->files = nwork;
    c.resumed = load_state(job->state_path, &c.nresumed);
    if (job->state_path) {
        c.state = fopen(job->state_path, "a");
        if (!c.state) c.stop = c.setup_error = 1;
    }
    pthread_mutex_init(&c.lock, NULL);
    unsigned threads = job->threads < 1 ? 1 : job->threads > 4 ? 4 : job->threads;
    pthread_t th[4];
    unsigned started = 0;
    for (; started < threads; ++started)
        if (pthread_create(&th[started], NULL, worker, &c)) break;
    if (!started) worker(&c);
    for (unsigned i = 0; i < started; ++i) pthread_join(th[i], NULL);
    pthread_mutex_destroy(&c.lock);
    if (c.state) {
        if (ferror(c.state) || fflush(c.state) || fsync(fileno(c.state))) c.setup_error = 1;
        if (fclose(c.state)) c.setup_error = 1;
    }
    for (size_t i = 0; i < c.nresumed; ++i) free(c.resumed[i].path);
    free(c.resumed);
    for (size_t i = 0; i < ntri; ++i) free(tri[i]);
    free(tri); free(work); free(items);
    close_all(c.bsa, job->narchives);
    return c.setup_error ? SKYRIM_MESHPACK_WRITE_FAILED : 0;
}
