/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_requirements.h"
#include "mod_hdt_xml.h"
#include "mod_analyze.h"
#include "mod_plugins.h"
#include "classic_pex.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { PATH_MAX_BYTES = 4096, PEX_LIMIT = 8 << 20 };

/* 1 regular file found (path filled), 0 absent, -1 link, alias or error. */
static int resolve(const char *root, const char *relative, char *out, size_t capacity) {
    char current[PATH_MAX_BYTES], part[256];
    if (!root || !*root) return -1;
    size_t root_length = strnlen(root, sizeof current);
    if (root_length == sizeof current) return -1;
    /* A trailing slash makes lstat follow a link to a directory. */
    while (root_length > 1 && root[root_length - 1] == '/') --root_length;
    memcpy(current, root, root_length);
    current[root_length] = '\0';
    struct stat st;
    if (lstat(current, &st)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return -1;
    while (*relative) {
        size_t n = strcspn(relative, "/");
        if (!n || n >= sizeof part) return -1;
        memcpy(part, relative, n);
        part[n] = 0;
        char next[PATH_MAX_BYTES];
        int found = skyrim_plugin_lookup_child_path(current, part, next, sizeof next);
        if (found < 0) return -1;
        if (!found) return 0;
        /* An entry disappearing after a successful scan is not evidence
         * that the lower-priority package supplies this requirement. */
        if (lstat(next, &st)) return -1;
        relative += n;
        const int last = !*relative;
        if (S_ISLNK(st.st_mode) || (last ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode))) return -1;
        if (!last) ++relative;
        memcpy(current, next, strlen(next) + 1);
    }
    if (strlen(current) >= capacity) return -1;
    memcpy(out, current, strlen(current) + 1);
    return 1;
}

/* The last root holding the file wins, as in the launch view. */
static int winner(const char *const *roots, size_t count, const char *relative, char *out, size_t capacity) {
    for (size_t i = count; i-- > 0;) {
        int r = resolve(roots[i], relative, out, capacity);
        if (r) return r;
    }
    return 0;
}

static unsigned char *read_file(const char *path, size_t limit, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || (uintmax_t)st.st_size > limit) {
        close(fd);
        return NULL;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    size_t length = (size_t)st.st_size;
    unsigned char *bytes = malloc(length ? length : 1);
    int bad = !bytes || fread(bytes, 1, length, f) != length || fgetc(f) != EOF || ferror(f);
    fclose(f);
    if (bad) { free(bytes); return NULL; }
    *size = length;
    return bytes;
}

static int read_hdt_resource(const char *const *roots, size_t count, const char *relative, size_t limit, size_t *provider,
                                unsigned char **bytes, size_t *size) {
    if ((!roots && count) || !provider || !bytes || !size) return -1;
    *provider = SIZE_MAX;
    *bytes = NULL;
    *size = 0;
    for (size_t i = count; i-- > 0;) {
        char path[PATH_MAX_BYTES];
        int found = resolve(roots[i], relative, path, sizeof path);
        if (!found) continue;
        if (found < 0) return -1;
        *provider = i;
        *bytes = read_file(path, limit, size);
        return *bytes ? 1 : -1;
    }
    return 0;
}

int skyrim_hdt_default_xml_read(const char *const *roots, size_t count, size_t *provider,
                                unsigned char **bytes, size_t *size) {
    return read_hdt_resource(roots, count, "SKSE/Plugins/hdtPhysicsExtensionsDefaultBBP.xml",
                             SKYRIM_HDT_XML_LIMIT, provider, bytes, size);
}

const char *skyrim_hdt_skeleton_path(bool female) {
    return female ? "meshes/actors/character/character assets female/skeleton_female.nif"
                  : "meshes/actors/character/character assets/skeleton.nif";
}

int skyrim_hdt_loose_skeleton_read(const char *const *roots, size_t count, bool female,
                                   size_t *provider, unsigned char **bytes, size_t *size) {
    return read_hdt_resource(roots, count, skyrim_hdt_skeleton_path(female),
                             HDT_SKELETON_LIMIT, provider, bytes, size);
}

static SkyrimSkyUIRequirement check_skse_script(const char *path) {
    size_t size = 0;
    unsigned char *bytes = read_file(path, PEX_LIMIT, &size);
    if (!bytes) return SKYRIM_SKYUI_REQ_SKSE_SCRIPT_INVALID;
    SksePexNative *natives = calloc(SKSE_PEX_MAX_ROWS, sizeof *natives);
    SkyrimSkyUIRequirement result = SKYRIM_SKYUI_REQ_SKSE_SCRIPT_INVALID;
    if (natives) {
        SksePexInventory inventory = {.natives = natives, .native_capacity = SKSE_PEX_MAX_ROWS};
        if (skse_pex_inspect(bytes, size, &inventory) == SKSE_PEX_OK) {
            for (size_t i = 0; i < inventory.native_count; ++i) {
                const SksePexNative *fn = &natives[i];
                if (fn->global && !fn->state.length && !fn->count && skse_pex_text_equal(fn->result, "int") &&
                    skse_pex_text_equal(fn->script, "skse") && skse_pex_text_equal(fn->name, "getversionrelease")) {
                    result = SKYRIM_SKYUI_REQ_OK;
                    break;
                }
            }
        }
    }
    free(natives);
    free(bytes);
    return result;
}

int skyrim_skyui_requirements(const char *const *roots, size_t count, SkyrimSkyUIRequirements *out) {
    if (!out || (count && !roots)) return EINVAL;
    *out = (SkyrimSkyUIRequirements){.status = SKYRIM_SKYUI_REQ_SKYUI_ABSENT,
                                     .support_expected = SKYRIM_SKYUI_SUPPORT_SCRIPTS};
    char path[PATH_MAX_BYTES];
    int found = winner(roots, count, "SkyUI.esp", path, sizeof path);
    if (found < 0) { out->status = SKYRIM_SKYUI_REQ_UNREADABLE; return 0; }
    if (!found) return 0;

    found = winner(roots, count, "SkyUI.bsa", path, sizeof path);
    if (found < 0) { out->status = SKYRIM_SKYUI_REQ_UNREADABLE; return 0; }
    unsigned char header[8] = {0};
    FILE *f = found ? fopen(path, "rb") : NULL;
    size_t got = f ? fread(header, 1, sizeof header, f) : 0;
    if (f) fclose(f);
    uint32_t version = (uint32_t)header[4] | (uint32_t)header[5] << 8 | (uint32_t)header[6] << 16 |
                       (uint32_t)header[7] << 24;
    if (!found || got < sizeof header || memcmp(header, "BSA\0", 4) || version != 104) {
        out->status = SKYRIM_SKYUI_REQ_SKYUI_ARCHIVE_UNSUPPORTED;
        return 0;
    }

    static const char *const support[] = {"Scripts/UI.pex", "Scripts/UICallback.pex",
                                          "Scripts/Input.pex", "Scripts/StringUtil.pex"};
    for (size_t i = 0; i < sizeof support / sizeof *support; ++i)
        if (winner(roots, count, support[i], path, sizeof path) > 0) ++out->support_present;

    found = winner(roots, count, "Scripts/SKSE.pex", path, sizeof path);
    out->status = found < 0 ? SKYRIM_SKYUI_REQ_UNREADABLE
                : !found ? SKYRIM_SKYUI_REQ_SKSE_SCRIPT_MISSING : check_skse_script(path);
    return 0;
}

int skyrim_xpmse_requirements(const char *const *roots, size_t count, SkyrimXpmseRequirements *out) {
    if (!out || (count && !roots)) return EINVAL;
    *out = (SkyrimXpmseRequirements){0};
    /* The character graphs may also be stock. These paths do not establish
     * which configuration produced the files. */
    static const char *const hkx[SKYRIM_XPMSE_FNIS_HKX] = {
        "meshes/actors/character/characters/defaultmale.hkx",
        "meshes/actors/character/characters female/defaultfemale.hkx",
        "meshes/actors/character/behaviors/FNIS_FNISBase_Behavior.hkx",
    };
    char path[PATH_MAX_BYTES];
    for (size_t i = 0; i < SKYRIM_XPMSE_FNIS_HKX; ++i) {
        int found = winner(roots, count, hkx[i], path, sizeof path);
        if (!found) continue;
        FILE *f = found > 0 ? fopen(path, "rb") : NULL;
        if (!f) { ++out->unreadable; continue; }
        unsigned char head[64];
        size_t length = fread(head, 1, sizeof head, f);
        int error = ferror(f);
        fclose(f);
        if (error) { ++out->unreadable; continue; }
        unsigned pointers = skyrim_hkx_pointer_bytes(head, length);
        if (pointers == 4) ++out->fnis_hkx32;
        else if (pointers == 8) ++out->fnis_hkx64;
        else ++out->fnis_hkx_unknown;
    }
    static const char *const lists[SKYRIM_XPMSE_FNIS_LISTS] = {
        "meshes/animationdatasinglefile.txt", "meshes/animationsetdatasinglefile.txt",
    };
    for (size_t i = 0; i < SKYRIM_XPMSE_FNIS_LISTS; ++i) {
        int found = winner(roots, count, lists[i], path, sizeof path);
        if (found < 0) ++out->unreadable;
        if (found > 0) ++out->fnis_lists;
    }
    int found = winner(roots, count, "FNIS.esp", path, sizeof path);
    if (found < 0) ++out->unreadable;
    out->fnis_plugin = found > 0;
    found = winner(roots, count, "Scripts/SKSE.pex", path, sizeof path);
    if (found < 0) ++out->unreadable;
    if (found > 0) out->skse_script = check_skse_script(path) == SKYRIM_SKYUI_REQ_OK;

    found = winner(roots, count, "SKSE/Plugins/nioverride.dll", path, sizeof path);
    if (found < 0) ++out->unreadable;
    if (found > 0) out->nioverride = 1;
    return 0;
}
