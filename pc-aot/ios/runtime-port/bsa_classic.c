/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "bsa_classic.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

typedef struct {
    union { const uint8_t *folder_record; const char *name; };
    uint32_t size, offset;
} Entry;
struct SkyrimBsa { int fd; uint32_t flags; Entry *e; size_t n; char *paths; };

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int pread_all(int fd, void *buf, size_t n, off_t at) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = pread(fd, p, n, at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r; n -= (size_t)r; at += r;
    }
    return 0;
}

static int valid_name_component(const uint8_t *name, size_t n) {
    static const uint8_t reserved[256] = {
        ['"'] = 1, ['*'] = 1, ['/'] = 1, [':'] = 1, ['<'] = 1,
        ['>'] = 1, ['?'] = 1, ['\\'] = 1, ['|'] = 1, [0x7f] = 1
    };
    if (!n || name[n - 1] == '.' || name[n - 1] == ' ') return 0;
    for (size_t i = 0; i < n; ++i)
        if (name[i] < 0x20 || reserved[name[i]]) return 0;
    return 1;
}

/* Mesh output uses archive member names relative to a private work directory. */
static int valid_folder_name(const uint8_t *name, size_t n) {
    if (!n) return 1;   /* the archive may have a root-level file */
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        if (name[i] != '/' && name[i] != '\\') continue;
        if (!valid_name_component(name + start, i - start)) return 0;
        start = i + 1;
    }
    return valid_name_component(name + start, n - start);
}

void skyrim_bsa_close(SkyrimBsa *a) {
    if (!a) return;
    if (a->fd >= 0) close(a->fd);
    free(a->paths);
    free(a->e);
    free(a);
}

static int open_archive(int fd, size_t metadata_limit, SkyrimBsa **out) {
    *out = NULL;
    if (fd < 0) return -2;
    SkyrimBsa *a = calloc(1, sizeof *a);
    if (!a) { close(fd); return -1; }
    a->fd = fd;
    struct stat st;
    uint8_t h[36];
    if (fstat(a->fd, &st) || !S_ISREG(st.st_mode) || pread_all(a->fd, h, sizeof h, 0) || memcmp(h, "BSA\0", 4) || le32(h + 4) != 104) { skyrim_bsa_close(a); return -3; }
    const uint32_t folder_offset = le32(h + 8), flags = le32(h + 12), nfolders = le32(h + 16), nfiles = le32(h + 20);
    const uint32_t folder_names = le32(h + 24), file_names = le32(h + 28);
    a->flags = flags;
    if (folder_offset != 36 || nfolders > 1000000 || nfiles > 5000000 || !(flags & 1) || !(flags & 2)) { skyrim_bsa_close(a); return -3; }
    /* Every expanded path may repeat a full byte-length folder prefix. */
    const uint64_t maximum = sizeof *a + 1u + (uint64_t)nfolders * 17u +
        (uint64_t)nfiles * (16u + sizeof(Entry) + UINT8_MAX) + folder_names + (uint64_t)file_names * 2u;
    if (maximum > metadata_limit) { skyrim_bsa_close(a); return -4; }
    /* folder records (16 bytes each), then per folder: name (length byte + chars) and its file records (16 bytes each) */
    const size_t table_len = (size_t)nfolders * 16 + (size_t)nfiles * 16 + (size_t)nfolders + folder_names;
    const size_t total = table_len + file_names;
    if ((uint64_t)folder_offset + total > (uint64_t)st.st_size) { skyrim_bsa_close(a); return -4; }
    uint8_t *t = malloc(total ? total : 1);
    if (!t || pread_all(a->fd, t, total, folder_offset)) { free(t); skyrim_bsa_close(a); return -4; }
    if (nfiles) {
        a->e = malloc((size_t)nfiles * sizeof *a->e);
        if (!a->e) { free(t); skyrim_bsa_close(a); return -1; }
    }
    const uint8_t *names = t + table_len;
    size_t pos = (size_t)nfolders * 16, name_at = 0, path_bytes = 0, k = 0;
    for (uint32_t f = 0; f < nfolders; ++f) {
        const uint32_t count = le32(t + (size_t)f * 16 + 8);
        if (pos >= table_len) { free(t); skyrim_bsa_close(a); return -4; }
        const size_t len = t[pos++];
        if (len == 0 || pos + len > table_len) { free(t); skyrim_bsa_close(a); return -4; }
        uint8_t *folder = t + pos;
        /* A folder named "." is how real archives (for example SkyUI.bsa) store root-level files. It adds
         * no path part; ".." and every other name ending in a dot stay rejected. */
        const int root = len == 2 && folder[0] == '.';
        if (folder[len - 1] || (!root && !valid_folder_name(folder, len - 1))) {
            free(t); skyrim_bsa_close(a); return -4;
        }
        /* The table is private to this open. Normalize the shared directory
         * once, including its trailing separator, then copy it per member. */
        const size_t prefix = root || len == 1 ? 0 : len;
        if (prefix) {
            for (size_t q = 0; q + 1 < prefix; ++q)
                folder[q] = folder[q] == '\\' ? '/' : (uint8_t)tolower(folder[q]);
            folder[prefix - 1] = '/';
        }
        pos += len;
        for (uint32_t i = 0; i < count; ++i) {
            if (k >= nfiles || pos + 16 > table_len) { free(t); skyrim_bsa_close(a); return -4; }
            const uint8_t *rec = t + pos;
            pos += 16;
            const uint8_t *leaf = names + name_at;
            const uint8_t *end = memchr(leaf, 0, file_names - name_at);
            if (!end || !valid_name_component(leaf, (size_t)(end - leaf))) {
                free(t); skyrim_bsa_close(a); return -4;
            }
            size_t leaf_bytes = (size_t)(end - leaf) + 1;
            name_at += leaf_bytes;
            path_bytes += prefix + leaf_bytes;  /* covered by maximum above */
            a->e[k].folder_record = prefix ? folder - 1 : NULL;
            a->e[k].size = le32(rec + 8);
            a->e[k].offset = le32(rec + 12);
            ++k;
        }
    }
    if (k != nfiles) { free(t); skyrim_bsa_close(a); return -4; }
    if (path_bytes) {
        a->paths = malloc(path_bytes);
        if (!a->paths) { free(t); skyrim_bsa_close(a); return -1; }
    }
    /* The prior pass verified every terminator. All member names share the
     * archive's lifetime, so give callers stable pointers in one allocation. */
    char *path = a->paths;
    const uint8_t *leaf = names;
    for (size_t i = 0; i < k; ++i) {
        const uint8_t *folder = a->e[i].folder_record;
        a->e[i].name = path;
        if (folder) {
            memcpy(path, folder + 1, *folder);
            path += *folder;
        }
        while (*leaf) *path++ = (char)tolower(*leaf++);
        *path++ = '\0';
        ++leaf;
    }
    free(t);
    a->n = k;
    *out = a;
    return 0;
}

int skyrim_bsa_open(const char *path, SkyrimBsa **out) {
    return open_archive(open(path, O_RDONLY | O_CLOEXEC), SIZE_MAX, out);
}

int skyrim_bsa_open_at_limited(int directory, const char *name, size_t metadata_limit, SkyrimBsa **out) {
    *out = NULL;
    if (directory < 0 || !name || !valid_name_component((const uint8_t *)name, strlen(name))) return -2;
    const int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -2;
    struct stat parent, child;
    if (fstat(directory, &parent) || fstat(fd, &child) || child.st_dev != parent.st_dev || child.st_nlink != 1) {
        close(fd);
        return -2;
    }
    return open_archive(fd, metadata_limit, out);
}

size_t skyrim_bsa_count(const SkyrimBsa *a) { return a ? a->n : 0; }
const char *skyrim_bsa_name(const SkyrimBsa *a, size_t i) { return a && i < a->n ? a->e[i].name : NULL; }

/* Where the stored bytes start and how long they are; the embedded name (flag 0x100) is skipped. */
static int locate(const SkyrimBsa *a, const Entry *e, off_t *at, size_t *len, int *compressed) {
    size_t size = e->size & 0x3FFFFFFFu;
    off_t o = e->offset;
    *compressed = ((a->flags & 4) != 0) != ((e->size & 0x40000000u) != 0);
    if (a->flags & 0x100) {
        uint8_t n;
        if (pread_all(a->fd, &n, 1, o)) return -1;
        if (size < (size_t)n + 1u) return -1;
        o += 1 + n;
        size -= 1u + n;
    }
    *at = o;
    *len = size;
    return 0;
}

uint64_t skyrim_bsa_unpacked_size(const SkyrimBsa *a, size_t i) {
    if (!a || i >= a->n) return 0;
    off_t at; size_t len; int comp;
    if (locate(a, &a->e[i], &at, &len, &comp)) return 0;
    if (!comp) return len;
    uint8_t h[4];
    if (len < 4 || pread_all(a->fd, h, 4, at)) return 0;
    return le32(h);
}

int skyrim_bsa_read_limited(const SkyrimBsa *a, size_t i, size_t limit, uint8_t **out, size_t *size) {
    *out = NULL; *size = 0;
    if (!a || i >= a->n) return -1;
    off_t at; size_t len; int comp;
    if (locate(a, &a->e[i], &at, &len, &comp) || len > limit || len > 0x7FFFFFFFu) return -2;
    uint8_t *raw = malloc(len ? len : 1);
    if (!raw || pread_all(a->fd, raw, len, at)) { free(raw); return -3; }
    if (!comp) { *out = raw; *size = len; return 0; }
    if (len < 4) { free(raw); return -4; }
    const uint32_t original = le32(raw);
    if (original > limit || original > 0x7FFFFFFFu) { free(raw); return -4; }
    uint8_t *data = malloc(original ? original : 1);
    if (!data) { free(raw); return -1; }
    uLongf got = original;
    const int zr = uncompress(data, &got, raw + 4, (uLong)(len - 4));
    free(raw);
    if (zr != Z_OK || got != original) { free(data); return -5; }
    *out = data; *size = original;
    return 0;
}

int skyrim_bsa_read(const SkyrimBsa *a, size_t i, uint8_t **out, size_t *size) {
    return skyrim_bsa_read_limited(a, i, 0x7FFFFFFFu, out, size);
}
