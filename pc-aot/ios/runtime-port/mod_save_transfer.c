/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "mod_save_transfer.h"
#include "inspect.h"
#include "generation.h"
#include "mod_analyze.h"
#include "save_paths.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(__APPLE__) && defined(O_NOFOLLOW_ANY)
#define TRANSFER_NOFOLLOW O_NOFOLLOW_ANY
#else
#define TRANSFER_NOFOLLOW O_NOFOLLOW
#endif

static int selected_limit(const char *leaf) {
    if (skse_save_stem(leaf)) return SKSE_PAIR_MAX_ESS;
    size_t size = leaf ? strnlen(leaf, NAME_MAX + 1) : 0;
    if (size <= 5 || size > NAME_MAX || !skse_save_ascii_equal(leaf + size - 5, ".skse", 5))
        return 0;
    char base[NAME_MAX + 1];
    memcpy(base, leaf, size - 5);
    memcpy(base + size - 5, ".ess", sizeof ".ess");
    return skse_save_stem(base) ? SKSE_PAIR_MAX_COMPANION : 0;
}

static int regular_size(int fd, int limit, struct stat *info) {
    if (fstat(fd, info)) return errno;
    if (!S_ISREG(info->st_mode) || info->st_nlink != 1 || info->st_size <= 0) return EINVAL;
    return info->st_size > limit ? EFBIG : 0;
}

static int copy_bytes(int input, int output, off_t remaining) {
    unsigned char bytes[32 * 1024];
    while (remaining) {
        size_t want = remaining < (off_t)sizeof bytes ? (size_t)remaining : sizeof bytes;
        ssize_t got = read(input, bytes, want);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return got ? errno : ESTALE;
        for (ssize_t sent = 0; sent < got;) {
            ssize_t written = write(output, bytes + sent, (size_t)(got - sent));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return written ? errno : EIO;
            sent += written;
        }
        remaining -= got;
    }
    return 0;
}

int skyrim_save_transfer_stage(const char *directory, const char *source, const char *leaf) {
    const int limit = selected_limit(leaf);
    if (!limit || !directory || !source) return EINVAL;
    int input = open(source, O_RDONLY | O_NONBLOCK | O_CLOEXEC | TRANSFER_NOFOLLOW);
    if (input < 0) return errno;
    struct stat before, after;
    int error = regular_size(input, limit, &before);
    int target = -1, output = -1;
    if (!error) {
        target = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | TRANSFER_NOFOLLOW);
        if (target < 0) error = errno;
    }
    if (!error) {
        output = openat(target, leaf, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (output < 0) error = errno;
    }
    if (!error) error = copy_bytes(input, output, before.st_size);
    if (!error && fstat(input, &after)) error = errno;
    if (!error && !skse_save_same_version(&before, &after)) error = ESTALE;
    if (!error && fsync(output)) error = errno;
    if (output >= 0) {
        if (close(output) && !error) error = errno;
        if (error) (void)unlinkat(target, leaf, 0);
    }
    if (target >= 0) close(target);
    close(input);
    return error;
}

int skyrim_save_transfer_check(const char *directory, const char *ess, int *has_companion) {
    if (!has_companion || !directory || !skse_save_stem(ess)) return EINVAL;
    *has_companion = 0;
    const int dir = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | TRANSFER_NOFOLLOW);
    if (dir < 0) return errno;
    const int base = openat(dir, ess, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    int error = base < 0 ? errno : 0;
    struct stat before, after;
    if (!error) error = regular_size(base, SKSE_PAIR_MAX_ESS, &before);
    char path[PATH_MAX];
    int length = snprintf(path, sizeof path, "%s/%s", directory, ess);
    if (!error && (length < 0 || (size_t)length >= sizeof path)) error = ENAMETOOLONG;
    if (!error) {
        char *names = NULL;
        unsigned count = 0;
        unsigned char version[4];
        ssize_t read_version = pread(base, version, sizeof version, 17);
        if (read_version != (ssize_t)sizeof version || !version[0] ||
            skyrim_save_plugins(path, &names, &count)) error = EBADMSG;
        free(names);
    }
    if (!error) {
        SkseInspectInfo info;
        switch (skse_inspect_companion(directory, ess, &info)) {
        case SKSE_INSPECT_OK: *has_companion = 1; break;
        case SKSE_INSPECT_MISSING: break;
        case SKSE_INSPECT_LIMIT: error = EFBIG; break;
        case SKSE_INSPECT_BASE_MISSING:
        case SKSE_INSPECT_UNSTABLE: error = ESTALE; break;
        case SKSE_INSPECT_IO: error = EIO; break;
        default: error = EBADMSG; break;
        }
    }
    if (!error && fstatat(dir, ess, &after, AT_SYMLINK_NOFOLLOW)) error = errno;
    if (!error && !skse_save_same_version(&before, &after)) error = ESTALE;
    if (base >= 0) close(base);
    close(dir);
    return error;
}
