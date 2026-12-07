/* SPDX-License-Identifier: GPL-3.0-only
 * Classic plugin header reading and load-order selection. Startup only; no
 * game memory, guest addresses or original installation edits. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "mod_plugins.h"
#include "mod_file_generation.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum { TES4_HEADER_BYTES = 24, TES4_COMPRESSED = 0x00040000u };
static const char k_managed[] = "# Managed by SkyrimIOS Settings > MOD. Changes here are replaced at launch.\r\n";
enum { OFFICIAL_DLC_COUNT = 3 };
static const char *const official_plugins[] = {
    "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm",
    "HighResTexturePack01.esp", "HighResTexturePack02.esp", "HighResTexturePack03.esp"
};

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

size_t skyrim_plugin_header_size(const unsigned char *first8, size_t length) {
    if (!first8 || length < 8 || memcmp(first8, "TES4", 4)) return 0;
    uint32_t data = le32(first8 + 4);
    if (data > SKYRIM_PLUGIN_HEADER_MAX - TES4_HEADER_BYTES) return 0;
    return TES4_HEADER_BYTES + (size_t)data;
}

void skyrim_plugin_header_free(SkyrimPluginHeader *header) {
    if (!header) return;
    free(header->masters);
    memset(header, 0, sizeof *header);
}

const char *skyrim_plugin_master(const SkyrimPluginHeader *header, unsigned index) {
    if (!header || index >= header->master_count) return NULL;
    const char *p = header->masters;
    while (index--) p += strlen(p) + 1;
    return p;
}

int skyrim_plugin_parse_header(const unsigned char *bytes, size_t length,
                               SkyrimPluginHeader *out) {
    if (!out) return SKYRIM_PLUGIN_HEADER_NOT_TES4;
    memset(out, 0, sizeof *out);
    if (!bytes || length < 8 || memcmp(bytes, "TES4", 4)) return SKYRIM_PLUGIN_HEADER_NOT_TES4;
    size_t total = skyrim_plugin_header_size(bytes, length);
    if (!total) return SKYRIM_PLUGIN_HEADER_TOO_LARGE;
    if (length < total) return SKYRIM_PLUGIN_HEADER_TRUNCATED;
    uint32_t flags = le32(bytes + 8);
    if (flags & TES4_COMPRESSED) return SKYRIM_PLUGIN_HEADER_COMPRESSED;
    out->flags = flags;
    out->version = le16(bytes + 20);
    /* Retain only the names; large ONAM records in DLC and patches need
     * no allocation beyond the caller's input buffer. */
    size_t used = 0, capacity = 0;
    char *names = NULL;
    const unsigned char *p = bytes + TES4_HEADER_BYTES, *end = bytes + total;
    uint32_t pending = 0; int has_pending = 0;
    unsigned count = 0;
    int status = SKYRIM_PLUGIN_HEADER_OK;
    while (p < end) {
        if ((size_t)(end - p) < 6) { status = SKYRIM_PLUGIN_HEADER_BAD_SUBRECORD; break; }
        const unsigned char *type = p;
        size_t size = le16(p + 4);
        p += 6;
        if (has_pending) {
            if (size != 0) { status = SKYRIM_PLUGIN_HEADER_BAD_SUBRECORD; break; }
            size = pending; has_pending = 0;
        }
        if ((size_t)(end - p) < size) { status = SKYRIM_PLUGIN_HEADER_BAD_SUBRECORD; break; }
        if (!memcmp(type, "XXXX", 4)) {
            if (size != 4) { status = SKYRIM_PLUGIN_HEADER_BAD_SUBRECORD; break; }
            pending = le32(p); has_pending = 1;
        } else if (!memcmp(type, "MAST", 4)) {
            const unsigned char *nul = size ? memchr(p, 0, size) : NULL;
            size_t n = nul ? (size_t)(nul - p) : 0;
            if (!nul || !n || n >= SKYRIM_PLUGIN_NAME_MAX) { status = SKYRIM_PLUGIN_HEADER_BAD_MASTER; break; }
            if (used + n + 1 > capacity) {
                capacity = capacity ? capacity * 2 : 64;
                if (capacity < used + n + 1) capacity = used + n + 1;
                char *grown = realloc(names, capacity);
                if (!grown) { status = SKYRIM_PLUGIN_HEADER_NO_MEMORY; break; }
                names = grown;
            }
            memcpy(names + used, p, n + 1);
            used += n + 1;
            ++count;
        }
        p += size;
    }
    if (status == SKYRIM_PLUGIN_HEADER_OK && has_pending) status = SKYRIM_PLUGIN_HEADER_BAD_SUBRECORD;
    if (status != SKYRIM_PLUGIN_HEADER_OK) { free(names); memset(out, 0, sizeof *out); return status; }
    out->masters = names;
    out->master_count = count;
    return SKYRIM_PLUGIN_HEADER_OK;
}

int skyrim_plugin_name_valid(const char *name) {
    static const unsigned char forbidden[128] = {
        ['/'] = 1, ['\\'] = 1, [':'] = 1, ['*'] = 1, ['?'] = 1,
        ['"'] = 1, ['<'] = 1, ['>'] = 1, ['|'] = 1, ['#'] = 1
    };
    if (!name) return 0;
    size_t n = strlen(name);
    if (n < 5 || n >= SKYRIM_PLUGIN_NAME_MAX) return 0;
    const char *ext = name + n - 4;
    if (memcmp(ext, ".esp", 4) && memcmp(ext, ".esm", 4) &&
        strcasecmp(ext, ".esp") && strcasecmp(ext, ".esm")) return 0;
    if (name[0] == '.' || name[0] == ' ' || name[n - 5] == ' ') return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c > 0x7e || forbidden[c]) return 0;
    }
    return 1;
}

int skyrim_plugin_is_base(const char *name) {
    return name && (!strcasecmp(name, "Skyrim.esm") || !strcasecmp(name, "Update.esm"));
}

unsigned skyrim_plugin_dlc_bit(const char *name) {
    for (int i = 0; i < OFFICIAL_DLC_COUNT; ++i)
        if (name && !strcasecmp(name, official_plugins[i])) return 1u << i;
    return 0;
}

int skyrim_plugin_default_rank(const char *name, int is_master) {
    for (int i = 0; i < (int)(sizeof official_plugins / sizeof official_plugins[0]); ++i)
        if (name && !strcasecmp(name, official_plugins[i])) return i;
    return is_master ? 100 : 200;
}

static int is_master(const SkyrimPluginEntry *e) { return e->header && (e->header->flags & 1u); }

typedef struct { const char *name; size_t index; } PluginName;

static int compare_names(const void *a, const void *b) {
    const PluginName *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    if (c) return c;
    return (x->index > y->index) - (x->index < y->index);
}

static int compare_lookup(const void *key, const void *entry) {
    return strcasecmp(key, ((const PluginName *)entry)->name);
}

/* Sort by name and original position. After marking duplicates keep the first
 * row in each group, including disabled/unreadable entries, for master lookup. */
static size_t index_names(PluginName *names, const SkyrimPluginEntry *entries, size_t count,
                          SkyrimPluginState *state) {
    size_t n = 0, unique = 0;
    for (size_t i = 0; i < count; ++i)
        if (entries[i].name) names[n++] = (PluginName){entries[i].name, i};
    qsort(names, n, sizeof *names, compare_names);
    for (size_t first = 0; first < n;) {
        size_t end = first + 1;
        while (end < n && !strcasecmp(names[first].name, names[end].name)) ++end;
        /* A bad name never initiates a duplicate check. A later eligible row
         * (even one switched off) does mark all earlier enabled names. */
        size_t checked = end;
        while (checked > first && state[names[checked - 1].index] == SKYRIM_PLUGIN_BAD_NAME) --checked;
        if (checked > first + 1) {
            for (size_t j = first; j < checked; ++j)
                if (entries[names[j].index].enabled) state[names[j].index] = SKYRIM_PLUGIN_DUPLICATE;
        }
        names[unique++] = names[first];
        first = end;
    }
    return unique;
}

static long find_entry(const SkyrimPluginEntry *entries, size_t count, const PluginName *names,
                       size_t unique, const char *name) {
    if (names) {
        const PluginName *match = bsearch(name, names, unique, sizeof *names, compare_lookup);
        return match ? (long)match->index : -1;
    }
    for (size_t i = 0; i < count; ++i)
        if (entries[i].name && !strcasecmp(entries[i].name, name)) return (long)i;
    return -1;
}

typedef struct {
    size_t first_master;     /* offset into the resolved master indices */
    unsigned next_master;    /* masters before this are already placed */
    unsigned char placed;
} PluginOrderWork;

/* Resolve each header's names once. The packed strings can be traversed in
 * one pass; repeatedly indexing them also repeatedly scans their prefixes. */
static size_t *resolve_masters(const SkyrimPluginEntry *entries, size_t count, const SkyrimPluginState *state,
                               PluginOrderWork *work, const PluginName *names, size_t unique) {
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (state[i] != SKYRIM_PLUGIN_LOAD) continue;
        unsigned masters = entries[i].header->master_count;
        if (masters > SIZE_MAX / sizeof(size_t) - total) return NULL;
        work[i].first_master = total;
        total += masters;
    }
    size_t *indices = malloc((total ? total : 1) * sizeof *indices);
    if (!indices) return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (state[i] != SKYRIM_PLUGIN_LOAD) continue;
        const SkyrimPluginHeader *header = entries[i].header;
        const char *name = header->masters;
        for (unsigned m = 0; m < header->master_count; ++m) {
            size_t index = SIZE_MAX; /* Skyrim.esm and Update.esm are always loaded. */
            if (!skyrim_plugin_is_base(name)) {
                long match = find_entry(entries, count, names, unique, name);
                index = match < 0 ? count : (size_t)match;
            }
            indices[work[i].first_master + m] = index;
            name += strlen(name) + 1;
        }
    }
    return indices;
}

/* Mark entries whose masters are not loadable; repeat until stable. */
static void propagate(const SkyrimPluginEntry *entries, size_t count,
                      const PluginOrderWork *work, const size_t *masters, SkyrimPluginState *state, int *problem) {
    for (int changed = 1; changed;) {
        changed = 0;
        for (size_t i = 0; i < count; ++i) {
            if (state[i] != SKYRIM_PLUGIN_LOAD) continue;
            const SkyrimPluginHeader *h = entries[i].header;
            for (unsigned m = 0; m < h->master_count; ++m) {
                size_t j = masters[work[i].first_master + m];
                if (j == SIZE_MAX) continue;
                if (j == count || j == i || state[j] != SKYRIM_PLUGIN_LOAD) {
                    state[i] = SKYRIM_PLUGIN_MISSING_MASTER; problem[i] = (int)m; changed = 1; break;
                }
                if (is_master(&entries[i]) && !is_master(&entries[j])) {
                    state[i] = SKYRIM_PLUGIN_MASTER_AFTER; problem[i] = (int)m; changed = 1; break;
                }
            }
        }
    }
}

size_t skyrim_plugin_order(const SkyrimPluginEntry *entries, size_t count,
                           size_t *order_out, SkyrimPluginState *state, int *problem) {
    if (!count || !entries || !state || !problem || !order_out) return 0;
    /* Short lists and an unavailable temporary index use the linear path. */
    PluginName *names = count >= 24 && count <= SIZE_MAX / sizeof *names ? malloc(count * sizeof *names) : NULL;
    for (size_t i = 0; i < count; ++i) {
        problem[i] = -1;
        const SkyrimPluginEntry *e = &entries[i];
        if (!e->enabled) state[i] = SKYRIM_PLUGIN_OFF;
        else if (!skyrim_plugin_name_valid(e->name) || skyrim_plugin_is_base(e->name)) state[i] = SKYRIM_PLUGIN_BAD_NAME;
        else if (e->header_status != SKYRIM_PLUGIN_HEADER_OK || !e->header) state[i] = SKYRIM_PLUGIN_UNREADABLE;
        else state[i] = SKYRIM_PLUGIN_LOAD;
        if (!names && e->name && state[i] != SKYRIM_PLUGIN_BAD_NAME)
            for (size_t j = 0; j < i; ++j)
                if (entries[j].name && !strcasecmp(entries[j].name, e->name)) {
                    if (e->enabled) state[i] = SKYRIM_PLUGIN_DUPLICATE;
                    if (entries[j].enabled) state[j] = SKYRIM_PLUGIN_DUPLICATE;
                }
    }
    size_t unique = names ? index_names(names, entries, count, state) : 0;
    PluginOrderWork *work = calloc(count, sizeof *work);
    size_t *masters = work ? resolve_masters(entries, count, state, work, names, unique) : NULL;
    /* Let the required arrays use the optional index's memory on pressure. */
    int retry_without_index = names && !masters;
    free(names);
    if (retry_without_index) {
        if (!work) work = calloc(count, sizeof *work);
        if (work) masters = resolve_masters(entries, count, state, work, NULL, 0);
    }
    if (!masters) {
        free(work);
        for (size_t i = 0; i < count; ++i) if (state[i] == SKYRIM_PLUGIN_LOAD) state[i] = SKYRIM_PLUGIN_LIMIT;
        return 0;
    }
    propagate(entries, count, work, masters, state, problem);
    size_t loaded = 0;
    for (int group = 1; group >= 0; --group) {     /* masters, then plugins */
        for (;;) {
            long pick = -1;
            int remaining = 0;
            for (size_t i = 0; i < count && pick < 0; ++i) {
                if (state[i] != SKYRIM_PLUGIN_LOAD || work[i].placed || is_master(&entries[i]) != group) continue;
                remaining = 1;
                const SkyrimPluginHeader *h = entries[i].header;
                while (work[i].next_master < h->master_count) {
                    size_t j = masters[work[i].first_master + work[i].next_master];
                    if (j != SIZE_MAX && !work[j].placed) break;
                    ++work[i].next_master;
                }
                if (work[i].next_master == h->master_count) pick = (long)i;
            }
            if (pick >= 0) { work[pick].placed = 1; order_out[loaded++] = (size_t)pick; continue; }
            if (!remaining) break;
            /* Nothing in this group can be placed: the rest form or follow a
             * cycle. Block them, then re-check everything that needs them. */
            for (size_t i = 0; i < count; ++i)
                if (state[i] == SKYRIM_PLUGIN_LOAD && !work[i].placed && is_master(&entries[i]) == group)
                    state[i] = SKYRIM_PLUGIN_CYCLE;
            propagate(entries, count, work, masters, state, problem);
            break;
        }
    }
    free(masters);
    free(work);
    /* propagate() after a cycle can only block unplaced entries of the plugin
     * group, which is processed after the masters, so placed entries remain
     * loadable. Apply the engine slot limit in final order: a dependent
     * always follows its masters, so it is cut whenever a master is cut. */
    size_t limit = SKYRIM_PLUGIN_MAX_LOADED - SKYRIM_PLUGIN_BASE_COUNT, kept = 0;
    for (size_t k = 0; k < loaded; ++k) {
        size_t i = order_out[k];
        if (state[i] != SKYRIM_PLUGIN_LOAD) continue;
        if (kept >= limit) { state[i] = SKYRIM_PLUGIN_LIMIT; continue; }
        order_out[kept++] = i;
    }
    return kept;
}

char *skyrim_plugin_list_text(const SkyrimPluginEntry *entries,
                              const size_t *order, size_t loaded, size_t *out_bytes) {
    static const char base[] = "Skyrim.esm\r\nUpdate.esm\r\n";
    size_t bytes = sizeof k_managed - 1 + sizeof base - 1;
    for (size_t k = 0; k < loaded; ++k) bytes += strlen(entries[order[k]].name) + 2;
    char *text = malloc(bytes + 1), *p = text;
    if (!text) return NULL;
    memcpy(p, k_managed, sizeof k_managed - 1); p += sizeof k_managed - 1;
    memcpy(p, base, sizeof base - 1); p += sizeof base - 1;
    for (size_t k = 0; k < loaded; ++k) {
        size_t n = strlen(entries[order[k]].name);
        memcpy(p, entries[order[k]].name, n); p += n;
        *p++ = '\r'; *p++ = '\n';
    }
    *p = 0;
    if (out_bytes) *out_bytes = bytes;
    return text;
}

int skyrim_plugin_list_is_managed(const char *bytes, size_t length) {
    return bytes && length >= sizeof k_managed - 1 && !memcmp(bytes, k_managed, sizeof k_managed - 1);
}

int skyrim_plugin_publish_order(const char *profile, const SkyrimPluginEntry *entries, size_t count,
                                const size_t *order, size_t loaded, unsigned inherited_dlc) {
    if (loaded > count || (count && !entries) || (loaded && !order)) return EINVAL;
    if (!loaded) {
        unsigned excluded = 0;
        for (size_t i = 0; i < count; ++i)
            if (!entries[i].enabled) excluded |= skyrim_plugin_dlc_bit(entries[i].name);
        if (!(excluded & inherited_dlc)) return skyrim_plugin_apply_list(profile, NULL, 0);
    }
    size_t bytes = 0;
    char *text = skyrim_plugin_list_text(entries, order, loaded, &bytes);
    if (!text) return ENOMEM;
    int error = skyrim_plugin_apply_list(profile, text, bytes);
    free(text);
    return error;
}

static int child_path(const char *directory, const char *name, char *out, size_t capacity, int strict) {
    if (!directory || !name || !out || !capacity) { errno = EINVAL; return -1; }
    DIR *dir = opendir(directory);
    if (!dir && strict) return -1;
    const char *chosen = name;
    char found[SKYRIM_PLUGIN_NAME_MAX];
    int matches = 0;
    if (dir) {
        int read_error = 0;
        for (;;) {
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (!entry) {
                read_error = errno;
                break;
            }
            if (strcasecmp(entry->d_name, name)) continue;
            if (++matches > 1) break;
            if (strlen(entry->d_name) >= sizeof found) { matches = 2; break; }
            strcpy(found, entry->d_name);
        }
        if (closedir(dir) && !read_error) read_error = errno;
        if (strict && read_error) { errno = read_error; return -1; }
        if (matches > 1) { errno = EEXIST; return -1; }
        if (matches) chosen = found;
    }
    int n = snprintf(out, capacity, "%s/%s", directory, chosen);
    if (n < 0 || (size_t)n >= capacity) { errno = ENAMETOOLONG; return -1; }
    return matches ? 1 : 0;
}

int skyrim_plugin_lookup_child_path(const char *directory, const char *name, char *out, size_t capacity) {
    return child_path(directory, name, out, capacity, 1);
}

int skyrim_plugin_child_path(const char *directory, const char *name, char *out, size_t capacity) {
    return child_path(directory, name, out, capacity, 0);
}

int skyrim_plugin_file_present(const char *data, const char *name) {
    char path[4096];
    struct stat st;
    return skyrim_plugin_name_valid(name) && skyrim_plugin_lookup_child_path(data, name, path, sizeof path) == 1 &&
           !lstat(path, &st) && S_ISREG(st.st_mode);
}

static int compare_plugin_names(const void *a, const void *b) { return strcasecmp(a, b); }

int skyrim_plugin_directory_read(const char *data, SkyrimPluginDirectory *out) {
    if (!out) return EINVAL;
    *out = (SkyrimPluginDirectory){0};
    if (!data) return EINVAL;
    DIR *dir = opendir(data);
    if (!dir) return errno;
    struct stat before, after;
    int error = fstat(dirfd(dir), &before) ? errno : 0;
    size_t capacity = 0, count = 0, kept = 0;
    char (*names)[SKYRIM_PLUGIN_NAME_MAX] = NULL;
    while (!error) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { error = errno; break; }
        if (!skyrim_plugin_name_valid(entry->d_name)) continue;
        if (count == capacity) {
            if (capacity > SIZE_MAX / sizeof *names / 2) { error = ENOMEM; break; }
            capacity = capacity ? capacity * 2 : 16;
            void *next = realloc(names, capacity * sizeof *names);
            if (!next) { error = ENOMEM; break; }
            names = next;
        }
        strcpy(names[count++], entry->d_name);
    }
    if (!error && count) qsort(names, count, sizeof *names, compare_plugin_names);
    for (size_t i = 0; !error && i < count;) {
        size_t end = i + 1;
        while (end < count && !strcasecmp(names[i], names[end])) ++end;
        /* A symlink or directory with a colliding name also makes the file ambiguous. */
        if (end == i + 1) {
            struct stat st;
            if (fstatat(dirfd(dir), names[i], &st, AT_SYMLINK_NOFOLLOW)) error = errno;
            else if (S_ISREG(st.st_mode)) {
                if (kept != i) memmove(names[kept], names[i], strlen(names[i]) + 1);
                ++kept;
            }
        }
        i = end;
    }
    if (!error && stat(data, &after)) error = errno;
    if (!error) {
        SkyrimFileGeneration start = skyrim_file_generation(&before);
        if (!skyrim_file_generation_matches(&start, &after)) error = EAGAIN;
    }
    if (closedir(dir) && !error) error = errno;
    if (error) { free(names); return error; }
    out->names = names;
    out->count = kept;
    return 0;
}

int skyrim_plugin_directory_contains(const SkyrimPluginDirectory *directory, const char *name) {
    return directory && directory->count && skyrim_plugin_name_valid(name) &&
           bsearch(name, directory->names, directory->count, sizeof *directory->names, compare_plugin_names);
}

void skyrim_plugin_directory_free(SkyrimPluginDirectory *directory) {
    free(directory->names);
    *directory = (SkyrimPluginDirectory){0};
}

/* The baseline lives in the application-owned profile, never in the game's
 * Data folder. One leading byte distinguishes an absent file from an empty
 * one. It is durable before we publish a managed list. */
enum { MOD_LIST_LIMIT = 1024 * 1024 };
static int baseline_path(const char *profile, char *out, size_t capacity) {
    int n = snprintf(out, capacity, "%s/.skyrimios-plugin-baseline-v1", profile);
    return n >= 0 && (size_t)n < capacity;
}

static int valid_baseline(const char *bytes, size_t length) {
    return length && (bytes[0] == 1 || (length == 1 && bytes[0] == 0));
}

static int read_list_file(const char *path, size_t limit, char **bytes, size_t *size) {
    *bytes = NULL;
    *size = 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno;
    struct stat st;
    int e = 0;
    if (fstat(fd, &st)) e = errno;
    else if (!S_ISREG(st.st_mode) || st.st_size < 0 || (uint64_t)st.st_size > limit) e = EINVAL;
    if (!e && !(*bytes = malloc((size_t)st.st_size + 1))) e = ENOMEM;
    while (!e && *size < (size_t)st.st_size) {
        ssize_t n = read(fd, *bytes + *size, (size_t)st.st_size - *size);
        if (n > 0) *size += (size_t)n;
        else if (n == 0 || errno != EINTR) e = n == 0 ? EIO : errno;
    }
    close(fd);
    if (e) { free(*bytes); *bytes = NULL; *size = 0; }
    return e;
}

static int replace_list_file(const char *path, const char *bytes, size_t size) {
    char tmp[4096];
    if (snprintf(tmp, sizeof tmp, "%s.XXXXXX", path) >= (int)sizeof tmp) return ENAMETOOLONG;
    int fd = mkstemp(tmp);
    if (fd < 0) return errno;
    int e = 0;
    for (size_t pos = 0; pos < size;) {
        ssize_t n = write(fd, bytes + pos, size - pos);
        if (n > 0) pos += (size_t)n;
        else if (n == 0 || errno != EINTR) { e = n == 0 ? EIO : errno; break; }
    }
    if (!e && fsync(fd)) e = errno;
    if (close(fd) && !e) e = errno;
    if (!e && rename(tmp, path)) e = errno;
    if (e) unlink(tmp);
    return e;
}

static int profile_subdir(const char *parent, const char *name, int create, char *out, size_t size) {
    struct stat st;
    if (lstat(parent, &st) || !S_ISDIR(st.st_mode)) return ENOTDIR;
    int found = skyrim_plugin_child_path(parent, name, out, size);
    if (found < 0) return EINVAL;
    if (!found && create && mkdir(out, 0700) && errno != EEXIST) return errno;
    if (lstat(out, &st)) return errno;
    return S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
}

static int profile_list_path(const char *profile, int create, char *target, size_t capacity) {
    char docs[4096], folder[4096];
    int e = profile_subdir(profile, "Documents", create, docs, sizeof docs);
    if (!e) e = profile_subdir(docs, "Skyrim", create, folder, sizeof folder);
    if (!e && skyrim_plugin_child_path(folder, "plugins.txt", target, capacity) < 0) e = EINVAL;
    return e;
}

static unsigned listed_dlc(const char *bytes, size_t length) {
    unsigned bits = 0;
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && bytes[end] != '\r' && bytes[end] != '\n') ++end;
        size_t next = end + 1;
        while (start < end && (bytes[start] == ' ' || bytes[start] == '\t')) ++start;
        while (end > start && (bytes[end - 1] == ' ' || bytes[end - 1] == '\t')) --end;
        for (int i = 0; i < OFFICIAL_DLC_COUNT; ++i) {
            const char *name = official_plugins[i];
            if (strlen(name) == end - start && !strncasecmp(bytes + start, name, end - start))
                bits |= 1u << i;
        }
        start = next;
    }
    return bits;
}

int skyrim_plugin_read_profile_dlc(const char *profile, unsigned *enabled) {
    if (!profile || !enabled) return EINVAL;
    *enabled = 0;
    char path[4096], *bytes = NULL;
    size_t length = 0;
    int e = profile_list_path(profile, 0, path, sizeof path);
    if (!e) e = read_list_file(path, MOD_LIST_LIMIT, &bytes, &length);
    if (e == ENOENT) return 0;
    if (e) return e;
    if (skyrim_plugin_list_is_managed(bytes, length)) {
        free(bytes);
        if (!baseline_path(profile, path, sizeof path)) return EINVAL;
        e = read_list_file(path, MOD_LIST_LIMIT + 1, &bytes, &length);
        if (e) return e;
        if (!valid_baseline(bytes, length)) {
            free(bytes);
            return EINVAL;
        }
        if (bytes[0]) *enabled = listed_dlc(bytes + 1, length - 1);
    } else {
        *enabled = listed_dlc(bytes, length);
    }
    free(bytes);
    return 0;
}

int skyrim_plugin_apply_list(const char *profile, const char *list, size_t length) {
    char baseline[4096], target[4096];
    if (!profile || (list && (!skyrim_plugin_list_is_managed(list, length) || length > MOD_LIST_LIMIT)) ||
        !baseline_path(profile, baseline, sizeof baseline))
        return EINVAL;
    char *original = NULL, *current = NULL;
    size_t n_original = 0, n_current = 0;
    int e = read_list_file(baseline, MOD_LIST_LIMIT + 1, &original, &n_original);
    if (e == ENOENT && !list) return 0;  /* Fresh/vanilla: no scan, creation, or write. */
    if (e && e != ENOENT) return e;
    if (original && !valid_baseline(original, n_original)) { free(original); return EINVAL; }
    e = profile_list_path(profile, list != NULL, target, sizeof target);
    if (e) goto done;
    e = read_list_file(target, MOD_LIST_LIMIT, &current, &n_current);
    if (e && e != ENOENT) goto done;
    e = 0;
    int managed = skyrim_plugin_list_is_managed(current, n_current);
    if (list) {
        if (!managed) {
            char *snapshot = malloc(n_current + 1);
            if (!snapshot) { e = ENOMEM; goto done; }
            snapshot[0] = current != NULL;
            if (n_current) memcpy(snapshot + 1, current, n_current);
            e = replace_list_file(baseline, snapshot, n_current + 1);
            free(snapshot);
        } else if (!original) {
            /* A list from another installation has no local provenance. */
            e = EINVAL;
        }
        if (!e && (!current || n_current != length || memcmp(current, list, length)))
            e = replace_list_file(target, list, length);
    } else {
        /* Preserve a later external edit. Only replace our marked output. */
        if (managed) {
            if (original[0]) e = replace_list_file(target, original + 1, n_original - 1);
            else if (unlink(target)) e = errno;
        }
        if (!e && unlink(baseline)) e = errno;
    }
done:
    free(current); free(original);
    return e;
}
