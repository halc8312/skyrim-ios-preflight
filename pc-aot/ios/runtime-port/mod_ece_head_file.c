/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_head_file.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Geometry/graph validation belongs to the encoder. Check the container
 * here so a stream of the wrong type cannot acquire a .nif extension. */
static int classic_header(const unsigned char *bytes, size_t size) {
    static const char tag[] = "Gamebryo File Format, Version 20.2.0.7\n";
    static const unsigned char version[] = {7,0,2,20,1,12,0,0,0};
    const size_t offset = sizeof(tag)-1 + sizeof(version);
    static const unsigned char zero[4] = {0}, le_stream_version[] = {83,0,0,0};
    return bytes && size > offset+8 && !memcmp(bytes, tag, sizeof(tag)-1) &&
        !memcmp(bytes+sizeof(tag)-1, version, sizeof(version)) &&
        memcmp(bytes+offset, zero, sizeof zero) &&
        !memcmp(bytes+offset+4, le_stream_version, sizeof le_stream_version);
}

static int stage_file(int dir, char temporary[64]) {
    static _Atomic unsigned long long next;
    int fd;
    do {
        unsigned long long ticket = atomic_fetch_add(&next, 1);
        snprintf(temporary, 64, ".head-%ld-%llu.pending", (long)getpid(), ticket);
        fd = openat(dir, temporary, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EEXIST);
    return fd;
}

static int store_bytes(int fd, const unsigned char *bytes, size_t remaining) {
    while (remaining) {
        size_t chunk = remaining > 1024*1024 ? 1024*1024 : remaining;
        ssize_t n = write(fd, bytes, chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? EIO : errno;
        bytes += (size_t)n;
        remaining -= (size_t)n;
    }
    while (fsync(fd)) if (errno != EINTR) return errno;
    return 0;
}

int skyrim_ece_write_head_nif(int profile_directory, const void *bytes, size_t size,
                              char name[SKYRIM_ECE_HEAD_NAME_CAP]) {
    if (!name) return EINVAL;
    name[0] = '\0';
    if (profile_directory < 0 || !classic_header(bytes, size)) return EINVAL;
    if (mkdirat(profile_directory, SKYRIM_ECE_HEAD_FOLDER, 0700) && errno != EEXIST) return errno;
    int dir = openat(profile_directory, SKYRIM_ECE_HEAD_FOLDER, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if (dir < 0) return errno;
    char temporary[64], leaf[SKYRIM_ECE_HEAD_NAME_CAP];
    int fd = stage_file(dir, temporary);
    int error = fd < 0 ? errno : store_bytes(fd, bytes, size);
    if (fd >= 0) {
        if (close(fd) && !error) error = errno;
        if (!error) {
            error = ENOSPC;
            for (unsigned i = 1; i <= 999999; ++i) {
                snprintf(leaf, sizeof leaf, "Head-%04u.nif", i);
                if (!linkat(dir, temporary, dir, leaf, 0)) {
                    strcpy(name, leaf);
                    error = 0;
                    break;
                }
                if (errno != EEXIST) { error = errno; break; }
            }
        }
        unlinkat(dir, temporary, 0);
    }
    close(dir);
    return error;
}
