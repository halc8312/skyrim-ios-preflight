/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_papyrus_calls.h"
#include "bsa_classic.h"
#include "classic_pex.h"
#include "probe_asset_file.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static const char *const classes[] = {"StorageUtil", "JsonUtil", "PapyrusUtil", "ActorUtil", "MiscUtil", "ObjectUtil"};

SkyrimPapyrusCallStatus skyrim_papyrus_call_status(const SkyrimPapyrusCall *call, bool known_name,
    bool requested, bool same_profile, const SkyrimPapyrusLaunch *launch) {
    if (!call->modeled) {
        if (known_name) return PAPYRUS_ARGUMENT_COUNT;
        return call->native ? PAPYRUS_UNSUPPORTED_NATIVE : PAPYRUS_UNRESOLVED;
    }
    if (!launch->captured) return PAPYRUS_UNEXPLAINED;
    if (!same_profile) return PAPYRUS_OTHER_PROFILE;
    if (requested) return PAPYRUS_REQUESTED;
    if (launch->common != PAPYRUS_UNEXPLAINED) return launch->common;
    if (!launch->settings_ready) return PAPYRUS_UNEXPLAINED;
    if (!strcasecmp(call->script, "StorageUtil")) return launch->storage;
    if (!strcasecmp(call->script, "PapyrusUtil")) return launch->util;
    return PAPYRUS_UNEXPLAINED;
}
enum { CLASSES = sizeof classes / sizeof classes[0], MAX_ENTRIES = 4096, MAX_FILES = 256, MAX_BYTES = 32 << 20, MAX_SITES = 32768,
       MAX_ARCHIVES = 8, MAX_METADATA = 8 << 20 };

typedef struct {
    SksePexStaticCall calls[SKSE_PEX_MAX_CALLS];
    SksePexNative natives[SKSE_PEX_MAX_ROWS];
    SkyrimPapyrusCall declared[CLASSES * SKSE_PEX_MAX_ROWS];
    unsigned declarations, sites, providers[CLASSES];
    size_t remaining;
} Inventory;

static int directory(const char *path) {
    if (!path || !*path) return -1;
    int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY;
#ifdef O_NOFOLLOW_ANY
    // Darwin rejects O_NOFOLLOW_ANY combined with O_NOFOLLOW.
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
    char resolved[PATH_MAX];
    if (!realpath(path, resolved) || strcmp(path, resolved)) return -1;
#endif
    return open(path, flags);
}

typedef struct {
    char scripts[8], archives[MAX_ARCHIVES][256];
    unsigned count;
} Sources;

static bool list_sources(DIR *dir, Sources *sources) {
    for (unsigned n = 0; n < MAX_ENTRIES; ++n) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) return !errno;
        if (!strcasecmp(e->d_name, "Scripts")) {
            if (*sources->scripts) return false;
            memcpy(sources->scripts, e->d_name, sizeof sources->scripts);
        } else {
            const char *dot = strrchr(e->d_name, '.');
            if (!dot || strcasecmp(dot, ".bsa")) continue;
            if (sources->count == MAX_ARCHIVES || strlen(e->d_name) >= sizeof sources->archives[0]) return false;
            for (unsigned i = 0; i < sources->count; ++i)
                if (!strcasecmp(e->d_name, sources->archives[i])) return false;
            strcpy(sources->archives[sources->count++], e->d_name);
        }
    }
    return false;
}

static bool same(const SkyrimPapyrusCall *a, const SkyrimPapyrusCall *b) {
    return a->script == b->script && a->arity == b->arity && !strcasecmp(a->name, b->name);
}

static int by_name(const void *left, const void *right) {
    const SkyrimPapyrusCall *a = left, *b = right;
    int order = strcmp(a->script, b->script);
    if (!order) order = strcasecmp(a->name, b->name);
    return order ? order : (int)a->arity - (int)b->arity;
}

static bool member(SkyrimPapyrusCall *row, SksePexText name) {
    if (!name.length || name.length >= sizeof row->name) return false;
    memcpy(row->name, name.bytes, name.length);
    row->name[name.length] = 0;
    return strspn(row->name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == name.length;
}

static void inspect(Inventory *v, const char *file, const uint8_t *bytes, size_t size, SkyrimPapyrusCalls *out) {
    const char *provider = NULL;
    for (unsigned c = 0; c < CLASSES; ++c) {
        size_t len = strlen(classes[c]);
        if (strlen(file) == len + 4 && !strncasecmp(file, classes[c], len) && ++v->providers[c] == 1)
            provider = classes[c];
    }
    SksePexInventory inv = {.calls = v->calls, .call_capacity = SKSE_PEX_MAX_CALLS};
    if (provider) { inv.natives = v->natives; inv.native_capacity = SKSE_PEX_MAX_ROWS; }
    if (skse_pex_inspect(bytes, size, &inv) != SKSE_PEX_OK) { ++out->skipped; return; }
    ++out->checked;
    /* Only the named class file's own global native declarations can rule
     * out a script wrapper. Declarations alone aren't dependencies. */
    for (size_t i = 0; i < inv.native_count; ++i) {
        SksePexNative d = inv.natives[i];
        if (!d.global || d.state.length || !skse_pex_text_equal(d.script, provider)) continue;
        SkyrimPapyrusCall row = {.script = provider, .arity = d.count};
        if (!member(&row, d.name) || v->declarations == CLASSES * SKSE_PEX_MAX_ROWS) out->incomplete = true;
        else v->declared[v->declarations++] = row;
    }
    for (size_t i = 0; i < inv.call_count; ++i) {
        SksePexStaticCall site = inv.calls[i];
        SkyrimPapyrusCall row = {.arity = site.count};
        for (unsigned c = 0; c < CLASSES; ++c)
            if (skse_pex_text_equal(site.script, classes[c])) row.script = classes[c];
        if (!row.script) continue;
        if (v->sites == MAX_SITES) { out->incomplete = true; break; }
        ++v->sites;
        if (!member(&row, site.name)) { out->incomplete = true; continue; }
        unsigned j = 0;
        while (j < out->count && !same(&row, &out->calls[j])) ++j;
        if (j != out->count) continue;
        if (out->count == SKYRIM_PAPYRUS_CALL_ROWS) { out->incomplete = true; continue; }
        out->calls[out->count++] = row;
    }
}

static size_t file_limit(Inventory *v, SkyrimPapyrusCalls *out) {
    if (!v->remaining || out->checked + out->skipped >= MAX_FILES) { out->incomplete = true; return 0; }
    return v->remaining < SKSE_PEX_MAX_BYTES ? v->remaining : SKSE_PEX_MAX_BYTES;
}

static void loose(Inventory *v, int root, const char *scripts, SkyrimPapyrusCalls *out) {
    int fd = openat(root, scripts, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) { out->incomplete = true; return; }
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); out->incomplete = true; return; }
    for (unsigned n = 0; ; ++n) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) { if (errno) out->incomplete = true; break; }
        if (n == MAX_ENTRIES) { out->incomplete = true; break; }
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || strcasecmp(dot, ".pex")) continue;
        uint8_t *bytes = NULL;
        size_t size = 0, limit = file_limit(v, out);
        if (!limit) break;
        if (skse_probe_asset_read_unique(&fd, e->d_name, limit, &bytes, &size)) ++out->skipped;
        else {
            v->remaining -= size;
            inspect(v, e->d_name, bytes, size, out);
        }
        free(bytes);
    }
    if (closedir(dir)) out->incomplete = true;
}

static void packed(Inventory *v, int root, const char *name, SkyrimPapyrusCalls *out) {
    SkyrimBsa *a = NULL;
    if (skyrim_bsa_open_at_limited(root, name, MAX_METADATA, &a)) { out->incomplete = true; return; }
    size_t ids[MAX_FILES], count = 0;
    for (size_t i = 0; i < skyrim_bsa_count(a); ++i) {
        const char *path = skyrim_bsa_name(a, i);
        if (strncmp(path, "scripts/", 8) || strchr(path + 8, '/')) continue;
        const char *dot = strrchr(path + 8, '.');
        if (!dot || strcmp(dot, ".pex")) continue;
        if (count == MAX_FILES || strlen(path + 8) > 255) { out->incomplete = true; goto done; }
        for (size_t j = 0; j < count; ++j)
            if (!strcmp(path, skyrim_bsa_name(a, ids[j]))) { out->incomplete = true; goto done; }
        ids[count++] = i;
    }
    for (size_t j = 0; j < count; ++j) {
        const size_t i = ids[j];
        size_t limit = file_limit(v, out);
        if (!limit) break;
        uint64_t expected = skyrim_bsa_unpacked_size(a, i);
        if (!expected || expected > limit) { ++out->skipped; continue; }
        /* Bound both stored and inflated bytes even on repeated malformed
         * compressed entries. Charge the upper bound before reading. */
        if (limit > expected + 4096) limit = (size_t)expected + 4096;
        v->remaining -= limit;
        uint8_t *bytes = NULL;
        size_t size;
        if (skyrim_bsa_read_limited(a, i, limit, &bytes, &size) || size != expected) ++out->skipped;
        else inspect(v, skyrim_bsa_name(a, i) + 8, bytes, size, out);
        free(bytes);
    }
done:
    skyrim_bsa_close(a);
}

void skyrim_papyrus_calls(const char *data, SkyrimPapyrusModels models, SkyrimPapyrusCalls *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->incomplete = true;
    if (!models) return;
    int root = directory(data);
    if (root < 0) return;
    DIR *dir = fdopendir(root);
    if (!dir) { close(root); return; }
    Sources sources = {0};
    if (!list_sources(dir, &sources)) { closedir(dir); return; }
    Inventory *v = calloc(1, sizeof *v);
    if (!v) { closedir(dir); return; }
    v->remaining = MAX_BYTES;
    out->incomplete = false;
    if (*sources.scripts) loose(v, root, sources.scripts, out);
    const unsigned loose_count = out->checked;
    for (unsigned i = 0; i < sources.count; ++i) packed(v, root, sources.archives[i], out);
    out->archived = out->checked - loose_count;
    if (closedir(dir) || out->skipped) out->incomplete = true;
    qsort(out->calls, out->count, sizeof out->calls[0], by_name);
    for (unsigned i = 0; i < out->count; ++i) {
        SkyrimPapyrusCall *row = &out->calls[i];
        row->modeled = models(row->script, row->name, row->arity);
        /* An unexamined or overridden provider could be a script wrapper. */
        bool unique = false;
        for (unsigned c = 0; c < CLASSES; ++c)
            if (classes[c] == row->script) unique = v->providers[c] == 1;
        if (out->incomplete || !unique) continue;
        for (unsigned j = 0; j < v->declarations; ++j)
            if (same(row, &v->declared[j])) { row->native = true; break; }
    }
    free(v);
}
