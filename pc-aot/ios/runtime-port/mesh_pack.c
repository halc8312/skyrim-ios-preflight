/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "mesh_pack.h"
#include "mod_file_generation.h"

#include "bsa_classic.h"
#include "mesh_opt_core.h"
#include "mesh_opt_verify.h"

#include <dirent.h>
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
        for (size_t i = 0; i < count; ++i) {
            if (ends_with(items[i].name, ".tri")) continue;
            uint64_t size;
            if (skyrim_bsa_unpacked_size_checked(bsa[items[i].archive], items[i].index, &size) || size > UINT64_MAX - total) {
                total = 0;
                break;
            }
            total += size;
        }
        free(items);
    }
    close_all(bsa, narchives);
    return total;
}

int skyrim_meshpack_sources_match(const char *const *paths, size_t count, const SkyrimFileGeneration *generations) {
    if (!paths || !count || !generations) return 0;
    for (size_t i = 0; i < count; ++i) {
        struct stat st;
        if (!paths[i] || lstat(paths[i], &st) || !S_ISREG(st.st_mode) ||
            !skyrim_file_generation_matches(&generations[i], &st)) return 0;
    }
    return 1;
}

int skyrim_meshpack_estimate_checked(const char *const *paths, size_t count,
                                     SkyrimFileGeneration *generations, uint64_t *bytes) {
    if (!bytes) return EINVAL;
    *bytes = 0;
    if (!paths || !count || !generations) return EINVAL;
    for (size_t i = 0; i < count; ++i) {
        struct stat st;
        if (!paths[i]) return EINVAL;
        if (lstat(paths[i], &st)) return errno;
        if (!S_ISREG(st.st_mode)) return EINVAL;
        generations[i] = skyrim_file_generation(&st);
    }
    uint64_t estimate = skyrim_meshpack_estimate(paths, count);
    if (!skyrim_meshpack_sources_match(paths, count, generations)) return EAGAIN;
    if (!estimate) return EIO;
    *bytes = estimate;
    return 0;
}

/* An archive member is always lower-case. collect() keeps the winning archive for each path. */
static int compare_path(const void *key, const void *entry) {
    return strcmp((const char *)key, ((const Item *)entry)->name);
}

static unsigned targets_for_path(const SkyrimMeshPack *job, const Item *items, size_t count, const char *path) {
    unsigned targets = ends_with(path, ".bto") ? job->bto_targets : job->nif_targets;
    char morph[4096];
    size_t length = strlen(path);
    if (!strncmp(path, "meshes/actors/character/", 24) || length >= sizeof morph)
        return targets | SKYRIM_MESHOPT_NO_VERTEX_CHANGES;
    memcpy(morph, path, length - 4);
    memcpy(morph + length - 4, ".tri", 5);
    if (bsearch(morph, items, count, sizeof *items, compare_path)) targets |= SKYRIM_MESHOPT_NO_VERTEX_CHANGES;
    return targets;
}

typedef struct {
    const SkyrimMeshPack *job;
    SkyrimBsa **archives;
    Item *items;
    size_t count;
    uint64_t files_left, bytes_left;
    size_t total;
} MeshRecovery;

/* The geometry verifier alone permits equivalent triangle drawings. A recovered mesh may come
 * from a different archive, so require deterministic output bytes as well, including opaque
 * fields such as node metadata. Reproduce only this file, in memory. */
static int verify_recovered_mesh(const uint8_t *original, size_t original_size, const uint8_t *output,
                                 size_t size, unsigned targets) {
    if (size != original_size || memcmp(original, output, size)) {
        uint8_t *expected = NULL;
        size_t expected_size = 0;
        errno = 0;
        int rc = skyrim_meshopt_nif_ex(original, original_size, targets, &expected, &expected_size, NULL);
        int allocation_failed = errno == ENOMEM;
        int identical = !rc && expected_size == size && !memcmp(expected, output, size);
        skyrim_meshopt_free(expected);
        if (!identical) return allocation_failed ? -1 : 0;
    }
    const char *why;
    errno = 0;
    int rc = skyrim_meshopt_verify(original, original_size, output, size, targets, &why);
    if (!rc) return 1;
    return errno == ENOMEM || !strcmp(why, "out of memory") ? -1 : 0;
}

static int compare_existing_file(MeshRecovery *r, int fd, const char *path, const struct stat *st) {
    if (!S_ISREG(st->st_mode) || st->st_size <= 0 || !r->files_left ||
        (uint64_t)st->st_size > r->bytes_left || !(ends_with(path, ".nif") || ends_with(path, ".bto"))) return 0;
    const Item *source = bsearch(path, r->items, r->count, sizeof *r->items, compare_path);
    if (!source) return 0;
    /* Recovery can be deferred on memory pressure. Never allocate for the entire package. */
    const size_t limit = 128u << 20;
    if ((uint64_t)st->st_size > limit) return -1;
    const size_t size = (size_t)st->st_size;
    uint8_t *original = NULL;
    size_t original_size = 0;
    if (skyrim_bsa_read_limited(r->archives[source->archive], source->index, limit, &original, &original_size)) return -1;
    uint8_t *output = malloc(size);
    int result = -1;
    if (output) {
        size_t at = 0;
        while (at < size) {
            ssize_t n = read(fd, output + at, size - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            at += (size_t)n;
        }
        uint8_t trailing;
        ssize_t after;
        do { after = read(fd, &trailing, 1); } while (after < 0 && errno == EINTR);
        if (at == size && after == 0) {
            unsigned targets = targets_for_path(r->job, r->items, r->count, path);
            result = verify_recovered_mesh(original, original_size, output, size, targets);
        }
        free(output);
    }
    free(original);
    if (result == 1) {
        --r->files_left;
        r->bytes_left -= size;
        if (r->job->progress && r->job->progress(r->job->ctx, r->total - (size_t)r->files_left, r->total, path))
            return -1;
    }
    return result;
}

/* Consume dirfd. Descend by descriptor, so a link substituted in the tree cannot escape the package. */
static int compare_existing_dir(MeshRecovery *r, int fd, char *path, size_t prefix, size_t capacity, unsigned depth) {
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return -1; }
    int result = 1;
    while (result == 1) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) result = -1;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        size_t n = strlen(name);
        if (depth >= 64 || n + 2 > capacity - prefix) { result = -1; break; }
        memcpy(path + prefix, name, n + 1);
        struct stat st;
        if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW)) { result = -1; break; }
        if (!(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode))) { result = 0; break; }
        int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        int child = openat(fd, name, S_ISDIR(st.st_mode) ? flags | O_DIRECTORY : flags);
        if (child < 0) { result = -1; break; }
        if (S_ISDIR(st.st_mode)) {
            path[prefix + n] = '/';
            result = compare_existing_dir(r, child, path, prefix + n + 1, capacity, depth + 1);
        } else {
            if (fstat(child, &st)) result = -1;
            else result = compare_existing_file(r, child, path, &st);
            if (close(child)) result = -1;
        }
    }
    if (closedir(dir)) return -1;
    return result;
}

int skyrim_meshpack_verify_existing(const SkyrimMeshPack *job, uint64_t expected_files, uint64_t expected_bytes) {
    if (!job || !job->archives || !job->narchives || !job->out_dir) return -1;
    if (!expected_files || !expected_bytes) return 0;
    MeshRecovery r = {.job = job, .files_left = expected_files, .bytes_left = expected_bytes, .total = (size_t)expected_files};
    if (open_all(job->archives, job->narchives, &r.archives)) return -1;
    int result = -1;
    if (!collect((const SkyrimBsa *const *)r.archives, job->narchives, &r.items, &r.count)) {
        struct stat st;
        if (lstat(job->out_dir, &st) == 0) {
            if (!S_ISDIR(st.st_mode) || expected_files > r.count) result = 0;
            else {
                int fd = open(job->out_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                char path[4096];
                if (fd >= 0) result = compare_existing_dir(&r, fd, path, 0, sizeof path, 0);
                if (result == 1 && (r.files_left || r.bytes_left)) result = 0;
            }
        } else if (errno == ENOENT) result = 0;
    }
    free(r.items);
    close_all(r.archives, job->narchives);
    return result;
}

/* ---- progress file ------------------------------------------------------------------------------ */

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
    const Item *all_items;          /* includes .tri entries for the vertex-number check */
    size_t all_count;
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
                unsigned targets = targets_for_path(c->job, c->all_items, c->all_count, it->name);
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
    size_t nwork = 0;
    if (!work) { free(items); close_all(c.bsa, job->narchives); return -3; }
    for (size_t i = 0; i < count; ++i)
        if (!ends_with(items[i].name, ".tri")) work[nwork++] = items[i];
    c.items = work; c.count = nwork; c.all_items = items; c.all_count = count;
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
    free(work); free(items);
    close_all(c.bsa, job->narchives);
    return c.setup_error ? SKYRIM_MESHPACK_WRITE_FAILED : 0;
}
