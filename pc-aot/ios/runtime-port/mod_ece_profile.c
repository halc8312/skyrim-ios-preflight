/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_ece_profile.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *name;
    size_t size;
    const char *sha256;
} FileIdentity;

static const char *const character_assets[] = {"Meshes", "actors", "character", "character assets"};
enum { ASSET_DEPTH = sizeof character_assets / sizeof character_assets[0] };

typedef struct {
    const char *folder;
    FileIdentity file;
    SkyrimEcePartInfo info;
} PartIdentity;

#define ECE_HEAD_INFO {996, 124, 13, 12}
const SkyrimEcePartInfo skyrim_ece_profile_head_info = ECE_HEAD_INFO;

/* ECE 1.59 LE, 00 Main. The private-input test walks each entire ordinary
 * morph table, including the two files that have neither stock nose name.
 * These ordinals and negative results apply only to the exact file digest. */
static const PartIdentity parts[SKYRIM_ECE_PART_COUNT] = {
    [SKYRIM_ECE_PART_HEAD] = {NULL,
        {"FemaleHeadCharGen.tri", 803424, "39f940fcf6f2b3cb3f9ffefca09e5bc82ea676ec12251e4e61cf1abd5df09475"},
        ECE_HEAD_INFO},
    [SKYRIM_ECE_PART_EYES] = {NULL,
        {"EyesFemaleCharGen.tri", 48571, "1647decdc667dd725bf75af0561be570591181afc843203a96c6a2de66e815d7"},
        {176, 38, SKYRIM_ECE_MORPH_ABSENT, SKYRIM_ECE_MORPH_ABSENT}},
    [SKYRIM_ECE_PART_MOUTH] = {"Mouth",
        {"MouthHumanFCharGen.tri", 30723, "6d651ab2a21dd9356a81f58ab1d82157b5a09547d9bc591e7343f8065ebe16eb"},
        {141, 27, SKYRIM_ECE_MORPH_ABSENT, SKYRIM_ECE_MORPH_ABSENT}},
    [SKYRIM_ECE_PART_BROWS] = {"FaceParts",
        {"FemaleHeadBrowsCharGen.tri", 61621, "f626014f74aa20230f5c083e03c76ea9aec2bbd63ea2983b320d0473b39969f1"},
        {102, 89, 13, 12}},
    [SKYRIM_ECE_PART_MASK_LEFT] = {"FaceParts",
        {"FemaleHeadMaskLeftSideCharGen.tri", 122512, "d76f25391c9fb7896dc3860288ef74b934a20ea344a71f62e97c7a4b9878062a"},
        {150, 124, 13, 12}},
    [SKYRIM_ECE_PART_MASK_RIGHT] = {"FaceParts",
        {"FemaleHeadMaskRightSideCharGen.tri", 123324, "550a2ed70c4582bddc3613c2c121bed518fa9a812517a09126417be5aed24508"},
        {151, 124, 13, 12}},
};
static const FileIdentity races = {
    "CME_VanillaRaces.ini", 2832, "694fb7b161e4df9857b3139e27c6376c0444a00c3fd42f4d202a9467927c3723"
};
static const FileIdentity common[] = {
    {"HumanRaces_Slider.ini", 31405, "efedb3ae0e1bd7a591b06a0b6316b19ad58ea31029f5df4caa766c3664054ea8"},
    {"baseHeadFemale.tri", 803424, "acb351463ee77cd7a68cbe227adc651f43490cb42ef405b43e5233a7a57fe57c"},
    {"CME_HeadFemale.tri", 564171, "0491beb8586d8ac705d7ca246a4890f9f826cb45e8b0382eb7ee2a557b28c312"},
    {"ECEHeadFemale.tri", 1344402, "0ef14130814522db82ead87331ba017a59b9cd27dafcdacc04bdd06e0a421508"},
    {"RANs_HeadFemale.tri", 468274, "9282f9667ffde39aba8e758fe1dc8d9e435a6883dccba8d27b38313d8518bd85"},
    {"femalehead.tri", 323838, "35319e40e7d801ec7d644c3a30db047b93228e4b0f1366c2438e840f6f1e3e47"},
};

static DIR *entries_of(int parent) {
    /* An independent descriptor leaves the caller's directory offset alone. */
    int scan = openat(parent, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return NULL;
    DIR *entries = fdopendir(scan);
    if (!entries) close(scan);
    return entries;
}

static SkyrimEceProfileStatus open_child(int parent, const char *name, int flags, int *child) {
    DIR *entries = entries_of(parent);
    if (!entries) return SKYRIM_ECE_PROFILE_UNREADABLE;
    SkyrimEceProfileStatus result = SKYRIM_ECE_PROFILE_MISSING;
    char leaf[64];
    errno = 0;
    struct dirent *entry;
    while ((entry = readdir(entries))) {
        if (strcasecmp(name, entry->d_name)) continue;
        size_t length = strlen(entry->d_name);
        if (result == SKYRIM_ECE_PROFILE_MATCH || length >= sizeof leaf) {
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
            break;
        }
        memcpy(leaf, entry->d_name, length + 1);
        result = SKYRIM_ECE_PROFILE_MATCH;
    }
    if (errno) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (closedir(entries)) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    *child = openat(parent, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | flags);
    return *child < 0 ? SKYRIM_ECE_PROFILE_UNREADABLE : SKYRIM_ECE_PROFILE_MATCH;
}

static SkyrimEceProfileStatus open_directory(int root, const char *const *path, size_t count, int *directory) {
    int current = root;
    for (size_t i = 0; i < count; ++i) {
        int next;
        SkyrimEceProfileStatus result = open_child(current, path[i], O_DIRECTORY, &next);
        if (current != root) close(current);
        if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
        current = next;
    }
    *directory = current;
    return SKYRIM_ECE_PROFILE_MATCH;
}

static SkyrimEceProfileStatus check_default_ini_set(int cme) {
    DIR *entries = entries_of(cme);
    if (!entries) return SKYRIM_ECE_PROFILE_UNREADABLE;
    SkyrimEceProfileStatus result = SKYRIM_ECE_PROFILE_MATCH;
    errno = 0;
    struct dirent *entry;
    /* The release enumerates top-level *.ini files, including SliderScale.ini. */
    while ((entry = readdir(entries))) {
        const char *extension = strrchr(entry->d_name, '.');
        if (extension && !strcasecmp(extension, ".ini") && strcasecmp(entry->d_name, races.name)) {
            result = SKYRIM_ECE_PROFILE_NONDEFAULT;
            break;
        }
    }
    if (errno) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    closedir(entries);
    return result;
}

static bool same_digest(const uint8_t actual[32], const char *expected) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        if (hex[actual[i] >> 4] != expected[2 * i] || hex[actual[i] & 15] != expected[2 * i + 1]) return false;
    }
    return true;
}

static SkyrimEceProfileStatus read_preview_file(int root, const char *const *folders, size_t depth,
    const FileIdentity *file, bool (*digest)(const void *, size_t, uint8_t[32]), uint8_t **out) {
    int directory, fd;
    SkyrimEceProfileStatus result = open_directory(root, folders, depth, &directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = open_child(directory, file->name, O_NONBLOCK, &fd);
    close(directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;

    struct stat st;
    uint8_t *bytes = NULL;
    result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode)) {
        if (st.st_size != (off_t)file->size) result = SKYRIM_ECE_PROFILE_NONDEFAULT;
        else bytes = malloc(file->size);
    }
    if (bytes) {
        size_t count = 0;
        while (count < file->size) {
            ssize_t n = read(fd, bytes + count, file->size - count);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            count += (size_t)n;
        }
        uint8_t hash[32], extra;
        ssize_t tail;
        do { tail = read(fd, &extra, 1); } while (tail < 0 && errno == EINTR);
        if (count == file->size && tail == 0 && digest(bytes, count, hash))
            result = same_digest(hash, file->sha256) ? SKYRIM_ECE_PROFILE_MATCH : SKYRIM_ECE_PROFILE_NONDEFAULT;
    }
    close(fd);
    if (result == SKYRIM_ECE_PROFILE_MATCH) *out = bytes;
    else free(bytes);
    return result;
}

SkyrimEceProfileStatus skyrim_ece_profile_preview_assets(int data,
    bool (*digest)(const void *, size_t, uint8_t[32]), SkyrimEcePreviewAssets *out) {
    static const char *const settings[] = {"Meshes", "CharacterMakingExtender", "commonTriRaces"};
    if (!out) return SKYRIM_ECE_PROFILE_UNREADABLE;
    *out = (SkyrimEcePreviewAssets){0};
    if (data < 0 || !digest) return SKYRIM_ECE_PROFILE_UNREADABLE;
    uint8_t *ini = NULL, *tri = NULL;
    const FileIdentity *head = &parts[SKYRIM_ECE_PART_HEAD].file;
    SkyrimEceProfileStatus result = read_preview_file(data, settings, 3, &common[0], digest, &ini);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = read_preview_file(data, character_assets, ASSET_DEPTH, head, digest, &tri);
    if (result != SKYRIM_ECE_PROFILE_MATCH) { free(ini); return result; }
    *out = (SkyrimEcePreviewAssets){.ini=ini, .tri=tri, .ini_size=common[0].size, .tri_size=head->size};
    return SKYRIM_ECE_PROFILE_MATCH;
}

static SkyrimEceProfileStatus check_file(int directory, const FileIdentity *file, SkyrimEceProfileDigest digest,
                                         int *retain, struct stat *identity) {
    int fd;
    SkyrimEceProfileStatus result = open_child(directory, file->name, O_NONBLOCK, &fd);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    struct stat st;
    uint8_t actual[32];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    } else if (st.st_size != (off_t)file->size) {
        result = SKYRIM_ECE_PROFILE_NONDEFAULT;
    } else if (!digest(fd, file->size, actual)) {
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    } else if (!same_digest(actual, file->sha256)) {
        result = SKYRIM_ECE_PROFILE_NONDEFAULT;
    }
    if (result == SKYRIM_ECE_PROFILE_MATCH && retain) {
        // Record the metadata from before the digest to validate the retained file.
        *identity = st;
        *retain = fd;
    } else close(fd);
    return result;
}

static SkyrimEceProfileStatus check_profile(int data, SkyrimEceProfileDigest digest,
                                            int *face_fd, struct stat *identity) {
    static const char *const cme_path[] = {"Meshes", "CharacterMakingExtender"};
    if (data < 0 || !digest) return SKYRIM_ECE_PROFILE_UNREADABLE;
    int directory;
    SkyrimEceProfileStatus result = open_directory(data, character_assets, ASSET_DEPTH, &directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = check_file(directory, &parts[SKYRIM_ECE_PART_HEAD].file, digest, face_fd, identity);
    close(directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;

    int cme;
    result = open_directory(data, cme_path, 2, &cme);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = check_default_ini_set(cme);
    if (result == SKYRIM_ECE_PROFILE_MATCH) result = check_file(cme, &races, digest, NULL, NULL);
    if (result == SKYRIM_ECE_PROFILE_MATCH) result = open_child(cme, "commonTriRaces", O_DIRECTORY, &directory);
    close(cme);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    for (size_t i = 0; i < sizeof common / sizeof common[0] && result == SKYRIM_ECE_PROFILE_MATCH; ++i) {
        result = check_file(directory, &common[i], digest, NULL, NULL);
    }
    close(directory);
    return result;
}

SkyrimEceProfileStatus skyrim_ece_profile_check_female_nord(int data, SkyrimEceProfileDigest digest) {
    return check_profile(data, digest, NULL, NULL);
}

SkyrimEceProfileStatus skyrim_ece_profile_open_female_nord(int data, SkyrimEceProfileDigest digest, int *face_fd, struct stat *identity) {
    if (!face_fd || !identity) return SKYRIM_ECE_PROFILE_UNREADABLE;
    int retained = -1;
    const SkyrimEceProfileStatus result = check_profile(data, digest, &retained, identity);
    if (result != SKYRIM_ECE_PROFILE_MATCH && retained >= 0) {
        close(retained);
        retained = -1;
    }
    *face_fd = retained;
    return result;
}

static char lower_ascii(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static bool part_component(const char *path, size_t length, size_t *offset, const char *name, bool folder) {
    size_t i = *offset;
    for (; *name; ++name, ++i)
        if (i == length || lower_ascii(path[i]) != lower_ascii(*name)) return false;
    if (!folder) return i == length;
    if (i == length || (path[i] != '/' && path[i] != '\\')) return false;
    *offset = i + 1;
    return true;
}

SkyrimEcePart skyrim_ece_profile_part(const char *path, size_t length, bool relative) {
    if (!path || !length || length >= SKYRIM_ECE_PART_PATH_LIMIT) return SKYRIM_ECE_PART_UNKNOWN;
    size_t prefix = 0;
    for (size_t i = relative ? 1 : 0; i < ASSET_DEPTH; ++i)
        if (!part_component(path, length, &prefix, character_assets[i], true)) return SKYRIM_ECE_PART_UNKNOWN;
    for (unsigned id = SKYRIM_ECE_PART_HEAD; id < SKYRIM_ECE_PART_COUNT; ++id) {
        size_t pos = prefix;
        if (parts[id].folder && !part_component(path, length, &pos, parts[id].folder, true)) continue;
        if (part_component(path, length, &pos, parts[id].file.name, false)) return (SkyrimEcePart)id;
    }
    return SKYRIM_ECE_PART_UNKNOWN;
}

static bool part_unchanged(int fd, const struct stat *before) {
    struct stat after;
    if (fstat(fd, &after) || after.st_dev != before->st_dev || after.st_ino != before->st_ino ||
        after.st_mode != before->st_mode || after.st_nlink != before->st_nlink || after.st_size != before->st_size)
        return false;
#ifdef __APPLE__
    struct timespec m = before->st_mtimespec, c = before->st_ctimespec, am = after.st_mtimespec, ac = after.st_ctimespec;
#else
    struct timespec m = before->st_mtim, c = before->st_ctim, am = after.st_mtim, ac = after.st_ctim;
#endif
    return m.tv_sec == am.tv_sec && m.tv_nsec == am.tv_nsec && c.tv_sec == ac.tv_sec && c.tv_nsec == ac.tv_nsec;
}

SkyrimEceProfileStatus skyrim_ece_profile_open_part(int data, SkyrimEceProfileDigest digest, SkyrimEcePart part,
                                                   int *fd, struct stat *identity, SkyrimEcePartInfo *info) {
    if (fd) *fd = -1;
    if (identity) memset(identity, 0, sizeof *identity);
    if (info) *info = (SkyrimEcePartInfo){0, 0, SKYRIM_ECE_MORPH_UNKNOWN, SKYRIM_ECE_MORPH_UNKNOWN};
    if (data < 0 || !digest || !fd || !identity || !info) return SKYRIM_ECE_PROFILE_UNREADABLE;
    if (part <= SKYRIM_ECE_PART_UNKNOWN || part >= SKYRIM_ECE_PART_COUNT) return SKYRIM_ECE_PROFILE_NONDEFAULT;
    const PartIdentity *pin = &parts[part];
    /* The deployed view must stay stable. Retain parents from before each
     * scan to detect replacement or a new case alias during hashing. */
    int dirs[ASSET_DEPTH + 2] = {data}, retained = -1;
    struct stat parents[ASSET_DEPTH + 2], file;
    const size_t depth = ASSET_DEPTH + (pin->folder != NULL);
    size_t i = 0;
    SkyrimEceProfileStatus result;
    for (;;) {
        if (fstat(dirs[i], &parents[i]) || !S_ISDIR(parents[i].st_mode) ||
            parents[i].st_dev != parents[0].st_dev) {
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
            break;
        }
        if (i == depth) {
            result = check_file(dirs[i], &pin->file, digest, &retained, &file);
            break;
        }
        const char *folder = i < ASSET_DEPTH ? character_assets[i] : pin->folder;
        result = open_child(dirs[i], folder, O_DIRECTORY, &dirs[i + 1]);
        if (result != SKYRIM_ECE_PROFILE_MATCH) break;
        ++i;
    }
    for (;;) {
        if (result == SKYRIM_ECE_PROFILE_MATCH && !part_unchanged(dirs[i], &parents[i]))
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
        if (i == 0) break;
        if (close(dirs[i--])) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    }
    if (result == SKYRIM_ECE_PROFILE_MATCH &&
        (file.st_dev != parents[0].st_dev || file.st_nlink != 1 || !part_unchanged(retained, &file) ||
         lseek(retained, 0, SEEK_SET) != 0))
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (result == SKYRIM_ECE_PROFILE_MATCH) {
        *fd = retained;
        *identity = file;
        *info = pin->info;
    } else if (retained >= 0) close(retained);
    return result;
}
