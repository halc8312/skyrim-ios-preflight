/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_ece_save_slot.h"
#include "mod_ece_slot.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

enum { MAX_SAVE = 128 * 1024 * 1024, MAX_PLAYER = 4 * 1024 * 1024,
       MAX_CHANGES = 1000000, MAX_REFS = 4000000, PAGE_BYTES = 16384, MORPHS = 19 };

typedef struct {
    int fd;
    size_t size, page_start, page_length;
    unsigned char page[PAGE_BYTES];
} SaveReader;

/* The same bounded cursor works on file ranges and on the inflated player
 * record. It latches the first error so skipped or truncated fields never
 * manufacture a usable partial face. All offsets are within MAX_SAVE. */
typedef struct {
    SaveReader *file;
    const unsigned char *memory;
    size_t pos, end;
    int error;
} Cursor;

static int read_page(SaveReader *file, size_t offset) {
    size_t start = offset - offset % PAGE_BYTES;
    size_t length = file->size - start;
    if (length > PAGE_BYTES) length = PAGE_BYTES;
    file->page_length = 0;
    for (size_t done = 0; done < length;) {
        ssize_t n = pread(file->fd, file->page + done, length - done, (off_t)(start + done));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno;
        if (!n) return ESTALE;
        done += (size_t)n;
    }
    file->page_start = start;
    file->page_length = length;
    return 0;
}

static void take(Cursor *c, void *output, size_t n) {
    if (c->error) return;
    if (n > c->end - c->pos) { c->error = EINVAL; return; }
    if (!output || c->memory) {
        if (output && n) memcpy(output, c->memory + c->pos, n);
        c->pos += n;
        return;
    }
    unsigned char *out = output;
    SaveReader *file = c->file;
    while (n) {
        if (c->pos < file->page_start || c->pos - file->page_start >= file->page_length) {
            c->error = read_page(file, c->pos);
            if (c->error) return;
        }
        size_t local = c->pos - file->page_start;
        size_t part = file->page_length - local;
        if (part > n) part = n;
        memcpy(out, file->page + local, part);
        c->pos += part;
        out += part;
        n -= part;
    }
}

static uint32_t number(Cursor *c, unsigned width) {
    unsigned char b[4] = {0};
    take(c, b, width);
    if (c->error) return 0;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static Cursor slice(Cursor *c, size_t length) {
    Cursor sub = *c;
    take(c, NULL, length);
    sub.end = c->pos;
    sub.error = c->error;
    return sub;
}

static int finished(const Cursor *c) {
    return c->error ? c->error : c->pos == c->end ? 0 : EINVAL;
}

static void skip_field(Cursor *c) {
    uint32_t length = number(c, 2);
    take(c, NULL, length);
}

typedef struct {
    char race[64];
    unsigned sex;
} SaveAppearanceTarget;

static int read_header(Cursor *file, SaveAppearanceTarget *target) {
    unsigned char magic[13] = {0};
    take(file, magic, sizeof magic);
    if (file->error) return file->error;
    if (memcmp(magic, "TESV_SAVEGAME", sizeof magic)) return EINVAL;
    uint32_t length = number(file, 4);
    if (length > 4096) return E2BIG;
    Cursor head = slice(file, length);
    uint32_t version = number(&head, 4);
    if (head.error) return head.error;
    if (version != 9) return ENOTSUP;
    take(&head, NULL, 4);
    skip_field(&head);
    take(&head, NULL, 4);
    skip_field(&head); /* location */
    skip_field(&head); /* game date */
    size_t race_bytes = number(&head, 2);
    if (race_bytes && race_bytes < sizeof target->race) {
        take(&head, target->race, race_bytes);
        for (size_t i = 0; i < race_bytes; ++i) {
            unsigned char c = (unsigned char)target->race[i];
            if (!(('A' <= c && c <= 'Z') || ('a' <= c && c <= 'z') ||
                  ('0' <= c && c <= '9') || c == '_')) {
                target->race[0] = 0;
                break;
            }
        }
    } else {
        take(&head, NULL, race_bytes);
    }
    target->sex = number(&head, 2);
    take(&head, NULL, 16);
    uint32_t width = number(&head, 4);
    uint32_t height = number(&head, 4);
    int error = finished(&head);
    if (error) return error;
    if (width > 4096 || height > 4096) return E2BIG;
    take(file, NULL, (size_t)width * height * 3);
    uint32_t form_version = number(file, 1);
    if (file->error) return file->error;
    if (form_version != 74) return ENOTSUP;
    length = number(file, 4);
    Cursor plugins = slice(file, length);
    uint32_t count = number(&plugins, 1);
    uint32_t first = number(&plugins, 2);
    if (plugins.error) return plugins.error;
    if (!count || first != sizeof("Skyrim.esm") - 1) return EINVAL;
    char master[sizeof("Skyrim.esm") - 1] = {0};
    take(&plugins, master, sizeof master);
    if (plugins.error) return plugins.error;
    for (size_t i = 0; i < sizeof master; ++i) {
        char lower = master[i];
        if (lower >= 'A' && lower <= 'Z') lower = (char)(lower + ('a' - 'A'));
        if (lower != "skyrim.esm"[i]) return EINVAL;
    }
    for (uint32_t i = 1; i < count; ++i) skip_field(&plugins);
    return finished(&plugins);
}

/* Index only entries referring to player base 7. A bitset costs at most
 * 500 KB and avoids a random disk read per change on large saves. */
static int player_refs(Cursor *refs, unsigned char **out, uint32_t *count) {
    *count = number(refs, 4);
    if (refs->error) return refs->error;
    if (*count > MAX_REFS) return E2BIG;
    if (*count > (refs->end - refs->pos) / 4) return EINVAL;
    for (uint32_t i = 0; i < *count && !refs->error; ++i) {
        if (number(refs, 4) != 7) continue;
        if (!*out) {
            *out = calloc(((size_t)*count + 7) / 8, 1);
            if (!*out) return ENOMEM;
        }
        (*out)[i / 8] |= (unsigned char)(1u << (i % 8));
    }
    return refs->error;
}

typedef struct {
    Cursor bytes;
    uint32_t flags, expanded;
    bool found;
} PlayerChange;

static int locate_player(Cursor *file, PlayerChange *out) {
    uint32_t table[10];
    for (unsigned i = 0; i < 10; ++i) table[i] = number(file, 4);
    take(file, NULL, 60);
    if (file->error) return file->error;
    uint32_t refs_start = table[0], refs_end = table[1], start = table[4], end = table[5], count = table[9];
    if (!(file->pos <= table[2] && table[2] <= table[3] && table[3] <= start && start <= end &&
          end <= refs_start && refs_start <= refs_end && refs_end <= file->end)) return EINVAL;
    if (count > MAX_CHANGES) return E2BIG;
    if (count > (end - start) / 11) return EINVAL;
    Cursor refs = {.file=file->file, .pos=refs_start, .end=refs_end};
    Cursor changes = {.file=file->file, .pos=start, .end=end};
    unsigned char *players = NULL;
    uint32_t nrefs;
    int error = player_refs(&refs, &players, &nrefs);
    for (uint32_t i = 0; !error && i < count; ++i) {
        unsigned char ref[3] = {0};
        take(&changes, ref, 3);
        uint32_t key = (uint32_t)ref[0] << 16 | (uint32_t)ref[1] << 8 | ref[2];
        uint32_t refkind = key >> 22, value = key & 0x3fffff;
        uint32_t flags = number(&changes, 4);
        uint32_t type = number(&changes, 1);
        uint32_t version = number(&changes, 1);
        if (changes.error) { error = changes.error; break; }
        if (type >> 6 == 3 || !key || refkind == 3 || (!refkind && (!value || value > nrefs))) {
            error = EINVAL;
            break;
        }
        unsigned width = 1u << (type >> 6);
        uint32_t length = number(&changes, width);
        uint32_t expanded = number(&changes, width);
        Cursor raw = slice(&changes, length);
        if (changes.error) { error = changes.error; break; }
        bool player = refkind == 1 && value == 7;
        if (!refkind && players) player = (players[(value - 1) / 8] & (1u << ((value - 1) % 8))) != 0;
        if (!player) continue;
        if (out->found) { error = EINVAL; break; }
        if ((type & 63) != 9 || version != 74) { error = ENOTSUP; break; }
        if (length > MAX_PLAYER || expanded > MAX_PLAYER) { error = E2BIG; break; }
        *out = (PlayerChange){.bytes=raw, .flags=flags, .expanded=expanded, .found=true};
    }
    free(players);
    if (!error) error = finished(&changes);
    if (!error && !out->found) error = ENODATA;
    return error;
}

static void skip_counted(Cursor *c, unsigned item_width) {
    uint32_t first = number(c, 1);
    unsigned tag = first & 3;
    if (tag == 3) { c->error = EINVAL; return; }
    uint32_t count = (first | number(c, tag) << 8) >> 2;
    take(c, NULL, (size_t)count * item_width);
}

#define FLAG(n) (UINT32_C(1) << (n))
static int face_values(Cursor c, uint32_t flags, uint32_t words[MORPHS]) {
    const uint32_t known = FLAG(0)|FLAG(1)|FLAG(3)|FLAG(4)|FLAG(5)|FLAG(6)|FLAG(9)|FLAG(10)|
                           FLAG(11)|FLAG(12)|FLAG(13)|FLAG(24)|FLAG(25);
    if (flags & ~known) return ENOTSUP;
    if (flags & FLAG(0)) take(&c, NULL, 6);
    if (flags & FLAG(1)) take(&c, NULL, 24);
    if (flags & FLAG(6)) skip_counted(&c, 4);
    if (flags & FLAG(4)) for (unsigned i = 0; i < 3; ++i) skip_counted(&c, 3);
    if (flags & FLAG(3)) take(&c, NULL, 20);
    if (flags & FLAG(5)) skip_field(&c);
    if (flags & FLAG(9)) take(&c, NULL, 52);
    if (flags & FLAG(10)) take(&c, NULL, 3);
    if (flags & FLAG(25)) take(&c, NULL, 6);
    bool present = false;
    uint32_t has_face = (flags & FLAG(11)) ? number(&c, 1) : 0;
    if (has_face > 1) return EINVAL;
    if (has_face) {
        take(&c, NULL, 10);
        skip_counted(&c, 3);
        uint32_t has_shape = number(&c, 1);
        if (has_shape > 1) return EINVAL;
        if (has_shape) {
            uint32_t n = number(&c, 4);
            if (c.error) return c.error;
            if (n != MORPHS) return ENOTSUP;
            for (unsigned i = 0; i < MORPHS; ++i) {
                words[i] = number(&c, 4);
                if ((words[i] & 0x7f800000) == 0x7f800000) return EINVAL;
            }
            n = number(&c, 4);
            if (c.error) return c.error;
            if (n != 4) return ENOTSUP;
            take(&c, NULL, n * 4);
            present = true;
        }
    }
    if (flags & FLAG(24)) take(&c, NULL, 1);
    if (flags & FLAG(12)) take(&c, NULL, 3);
    if (flags & FLAG(13)) take(&c, NULL, 3);
    int error = finished(&c);
    return error ? error : present ? 0 : ENODATA;
}

static int player_values(PlayerChange change, uint32_t words[MORPHS]) {
    if (!change.expanded) return face_values(change.bytes, change.flags, words);
    size_t length = change.bytes.end - change.bytes.pos;
    if (!length) return EINVAL;
    unsigned char *packed = malloc(length), *plain = malloc((size_t)change.expanded + 1);
    int error = ENOMEM;
    if (packed && plain) {
        take(&change.bytes, packed, length);
        error = change.bytes.error;
        if (!error) {
            z_stream z = {.next_in=packed, .avail_in=(uInt)length, .next_out=plain, .avail_out=change.expanded+1};
            int status = inflateInit(&z);
            if (status == Z_OK) {
                status = inflate(&z, Z_FINISH);
                bool exact = status == Z_STREAM_END && !z.avail_in && z.total_out == change.expanded;
                inflateEnd(&z);
                if (exact) {
                    Cursor c = {.memory=plain, .end=change.expanded};
                    error = face_values(c, change.flags, words);
                } else error = status == Z_MEM_ERROR ? ENOMEM : EINVAL;
            } else error = status == Z_MEM_ERROR ? ENOMEM : EINVAL;
        }
    }
    free(plain);
    free(packed);
    return error;
}

/* The format is ASCII with six digits, rounded to nearest, ties to even.
 * Round the exact binary32 rational. Locale and floating-point rounding
 * mode cannot change the text, including its sign for -0 and subnormals. */
static unsigned millionths(uint32_t absolute) {
    uint32_t exponent = absolute >> 23;
    if (!exponent) return 0;
    unsigned shift = 150 - exponent;
    if (shift >= 64) return 0;
    uint64_t scaled = (uint64_t)((absolute & 0x7fffff) | 0x800000) * 1000000;
    unsigned whole = (unsigned)(scaled >> shift);
    uint64_t remainder = scaled - ((uint64_t)whole << shift), half = UINT64_C(1) << (shift - 1);
    return whole + (remainder > half || (remainder == half && (whole & 1)));
}

static bool same_snapshot(const struct stat *a, const struct stat *b) {
#ifdef __APPLE__
    struct timespec am = a->st_mtimespec, bm = b->st_mtimespec, ac = a->st_ctimespec, bc = b->st_ctimespec;
#else
    struct timespec am = a->st_mtim, bm = b->st_mtim, ac = a->st_ctim, bc = b->st_ctim;
#endif
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           am.tv_sec == bm.tv_sec && am.tv_nsec == bm.tv_nsec && ac.tv_sec == bc.tv_sec && ac.tv_nsec == bc.tv_nsec;
}

static int export_slot(int fd, char *output, size_t capacity, size_t *length, bool tag_target) {
    if (!output || !length) return EINVAL;
    struct stat before, after;
    if (fstat(fd, &before)) return errno;
    if (!S_ISREG(before.st_mode) || before.st_size < 0) return EINVAL;
    if (before.st_size > MAX_SAVE) return E2BIG;
    SaveReader source = {.fd=fd, .size=(size_t)before.st_size};
    Cursor file = {.file=&source, .end=source.size};
    PlayerChange change = {0};
    uint32_t words[MORPHS];
    SaveAppearanceTarget target = {0};
    int error = read_header(&file, &target);
    if (!error) error = locate_player(&file, &change);
    if (!error) error = player_values(change, words);
    if (fstat(fd, &after)) return errno;
    if (!same_snapshot(&before, &after)) return ESTALE;
    if (error) return error;
    static const char header[] = "# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n";
    char slot[SKYRIM_ECE_SAVE_SLOT_CAPACITY];
    memcpy(slot, header, sizeof header);
    size_t used = sizeof header - 1;
    if (tag_target) {
        int n = snprintf(slot + used, sizeof slot - used, "# SkyrimIOS race: %s\n",
                         target.race[0] ? target.race : "unknown");
        if (n < 0 || (size_t)n >= sizeof slot - used) return EOVERFLOW;
        used += (size_t)n;
        if (target.sex <= 1) {
            n = snprintf(slot + used, sizeof slot - used, "# SkyrimIOS sex: %u\n", target.sex);
            if (n < 0 || (size_t)n >= sizeof slot - used) return EOVERFLOW;
            used += (size_t)n;
        }
    }
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        uint32_t magnitude = words[i] & 0x7fffffff;
        if (magnitude > 0x3f800000) return ENOTSUP;
        unsigned fixed = millionths(magnitude);
        int n = snprintf(slot + used, sizeof slot - used, "%u,%s%u.%06u\n",
                         skyrim_ece_slot_field_id(i), words[i] >> 31 ? "-" : "", fixed / 1000000, fixed % 1000000);
        if (n < 0 || (size_t)n >= sizeof slot - used) return EOVERFLOW;
        used += (size_t)n;
    }
    if (capacity <= used) return ENOSPC;
    memcpy(output, slot, used + 1);
    *length = used;
    return 0;
}

int skyrim_ece_slot_from_save(int fd, char *output, size_t capacity, size_t *length) {
    return export_slot(fd, output, capacity, length, false);
}

int skyrim_ece_editor_slot_from_save(int fd, char *output, size_t capacity, size_t *length) {
    return export_slot(fd, output, capacity, length, true);
}
